/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Plaintext FSD flight plans in the store. See plans.h. */
#include "app/plans.h"

#include <string.h>

static int put(void *ctx, int cid, const char *callsign, const char *plan, unsigned long long session, long long now,
               long long changed_ms)
{
    app_plans *p = ctx;
    store_flightplan fp;
    size_t n = strlen(plan), k = strlen(callsign);
    int rc;
    if (n >= sizeof fp.plan || k >= sizeof fp.callsign)
        return -1;
    memset(&fp, 0, sizeof fp);
    fp.cid = cid;
    fp.session_id = (long long)session;
    memcpy(fp.callsign, callsign, k + 1u);
    memcpy(fp.plan, plan, n + 1u);
    fp.changed_ms = changed_ms;
    rc = store_fp_put(p->d, &fp, now);
    return rc == STORE_CONFLICT ? 0 : rc; /* a newer change is kept: nothing to do */
}

static int find(void *ctx, int cid, const char *callsign, long long now, char *out, size_t cap)
{
    app_plans *p = ctx;
    store_flightplan fp;
    size_t n;
    if (store_fp_find(p->d, cid, callsign, now - p->relink_s, &fp) != 0)
        return -1;
    n = strlen(fp.plan);
    if (n >= cap)
        return -1;
    memcpy(out, fp.plan, n + 1u);
    return 0;
}

static int touch(void *ctx, int cid, const char *callsign, unsigned long long session, long long now)
{
    app_plans *p = ctx;
    return store_fp_touch(p->d, cid, callsign, (long long)session, now);
}

long long app_plan_refresh_ms(long long relink_s)
{
    long long ms = relink_s * 1000 / 8;
    return ms < 60000 ? 60000 : ms > 3 * 3600000LL ? 3 * 3600000LL : ms;
}

void app_fsd_plans(app_plans *p, fsd_plans *out)
{
    if (p->relink_s <= 0)
        p->relink_s = APP_PLAN_RELINK_DEFAULT_S;
    memset(out, 0, sizeof *out);
    out->ctx = p;
    out->put = put;
    out->find = find;
    out->touch = touch;
    out->refresh_ms = app_plan_refresh_ms(p->relink_s);
}
