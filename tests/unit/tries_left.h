/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the limits on password attempts (net/pwguard.h) have left, for tests of
 * what counts and what is given back. */
#ifndef OPENFSD_TESTS_TRIES_LEFT_H
#define OPENFSD_TESTS_TRIES_LEFT_H

#include <string.h>

#include "net/pwguard.h"

#define TRIES_MAX 40

static void tries_left_go(pwg_try *t, int verdict)
{
    (void)t;
    (void)verdict;
}

/* How many more attempts from ip would be checked at once: all are asked for,
 * and given back. cid 0: the address's allowance in this lane. Otherwise with
 * PWG_LANE_NONE: what the account may be tried from there. */
static int tries_left(pwguard *g, int lane, int cid, const char *ip, long long now_ms)
{
    static pwg_try t[TRIES_MAX];
    int n, i;
    for (n = 0; n < TRIES_MAX; n++) {
        memset(&t[n], 0, sizeof t[n]);
        t[n].cid = cid;
        t[n].lane = lane;
        t[n].password = 1;
        t[n].owner = t;
        t[n].go = tries_left_go;
        if (pwg_ask(g, &t[n], ip, now_ms) != PWG_CHECK)
            break;
    }
    pwg_cancel(g, t); /* the last one may wait for the others */
    for (i = 0; i < n; i++)
        pwg_done(g, &t[i], PWG_UNCHECKED, now_ms);
    return n;
}

/* An attempt of somebody else who uses this guard: it is checked until pwg_done. */
static inline int others_try(pwguard *g, pwg_try *t, int lane, int cid, const char *ip, long long now_ms)
{
    memset(t, 0, sizeof *t);
    t->cid = cid;
    t->lane = lane;
    t->password = 1;
    t->owner = t;
    t->go = tries_left_go;
    return pwg_ask(g, t, ip, now_ms);
}

#endif
