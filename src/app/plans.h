/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Plaintext FSD flight plans in the store (fsd_config.plans): the FSD
 * server's callbacks, over store_fp_* by account and callsign, with the
 * relink window (--flight-plan-relink). Worker threads. */
#ifndef OPENFSD_APP_PLANS_H
#define OPENFSD_APP_PLANS_H

#include "fsd/server.h"
#include "store/store.h"

#define APP_PLAN_RELINK_DEFAULT_S 86400LL /* 24 h */

typedef struct {
    store *d;
    long long relink_s; /* a plan relinks within this long of its last activity */
} app_plans;

/* Fill out (fsd_config.plans) to use p, which must outlive the server. */
void app_fsd_plans(app_plans *p, fsd_plans *out);
/* How often an attached plan's activity is written again: an eighth of the
 * window, between 1 minute and 3 hours (the v2 server uses the same). */
long long app_plan_refresh_ms(long long relink_s);

#endif
