/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Plaintext pilots' flight plans kept in the store by account and callsign
 * (src/fsd/plans.c through src/app/plans.c): filed and amended plans are
 * stored, relinked at the next login with that callsign within the relink
 * window and announced to controllers, the FSD lines stay verbatim. */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "app/plans.h"
#include "fsd/control.h"
#include "fsd_client.h"
#include "harness.h"
#include "store/store.h"
#include "suites.h"

#define PLAN1 "I:B738/L:450:EIDW:1800:0:35000:KJFK:5:0:6:30:KBOS:remarks:ROUTE"
#define PLAN2 "I:B739/L:460:EIDW:1800:0:37000:KJFK:5:0:6:30:KBOS:amended:ROUTE2"

static void plans_auth(void *ctx, int cid, const char *secret, size_t len, fsd_auth_result *out)
{
    (void)ctx;
    memset(out, 0, sizeof *out);
    if (len == 2 && memcmp(secret, "pw", 2) == 0 && cid >= 1000 && cid <= 1010) {
        out->ok = 1;
        out->max_rating = 5;
    }
}

/* Pump until the store holds a plan for (cid, callsign) equal to want. */
static int wait_plan(env *e, store *d, int cid, const char *cs, const char *want)
{
    int round;
    store_flightplan fp;
    for (round = 0; round < 400; round++) {
        if (store_fp_get(d, cid, cs, &fp) == 0 && strcmp(fp.plan, want) == 0)
            return 0;
        pump(e, 1);
    }
    return -1;
}

static void logoff(env *e, tclient *c)
{
    int round;
    size_t before = fsd_count(e->srv);
    tc_close(c);
    for (round = 0; round < 400 && fsd_count(e->srv) >= before; round++)
        pump(e, 1);
    pump(e, 10); /* the end's write */
}

void suite_fsd_plans(void)
{
    env e;
    fsd_config c;
    app_plans ap;
    store *d;
    store_flightplan fp;
    tclient atc, p, q;
    char line[1024];
    long long now = (long long)time(NULL);
    int i;

    d = store_open(":memory:");
    T_ASSERT(d != NULL);
    if (d == NULL)
        return;
    for (i = 1000; i <= 1010; i++) {
        store_user u;
        memset(&u, 0, sizeof u);
        u.cid = i;
        memcpy(u.first_name, "User", 5);
        memcpy(u.password_hash, "x", 2);
        u.network_rating = 5;
        T_EQ_INT(store_user_create(d, &u), 0);
    }
    env_config(&c);
    c.auth = plans_auth;
    ap.d = d;
    ap.relink_s = 86400;
    app_fsd_plans(&ap, &c.plans);
    if (env_start_cfg(&e, &c) != 0) {
        T_CASE("fsd plans start");
        T_ASSERT(0);
        store_close(d);
        return;
    }
    login_atc(&e, &atc, "EIDW_TWR", 1000, 5);
    T_ASSERT(tc_expect(&e, &atc, "#TMserver:EIDW_TWR:Welcome", NULL, 0) == 0);
    tc_send(&e, &atc, "%EIDW_TWR:18700:4:50:5:53.42833:-6.26250:0"); /* an active controller may amend */

    T_CASE("fsd plans: a filed plan is relayed verbatim and stored by account and callsign");
    login_pilot(&e, &p, "AAL1", 1001, 101);
    tc_send(&e, &p, "$FPAAL1:*A:" PLAN1);
    T_ASSERT(tc_expect(&e, &atc, "$FPAAL1:*A:" PLAN1, NULL, 0) == 0);
    T_EQ_INT(wait_plan(&e, d, 1001, "AAL1", PLAN1), 0);
    T_ASSERT(store_fp_get(d, 1001, "AAL1", &fp) == 0 && fp.revision == 1 && fp.session_id != 0);

    T_CASE("fsd plans: a controller's amendment is stored under the pilot's account");
    tc_send(&e, &atc, "$AMEIDW_TWR:SERVER:AAL1:" PLAN2);
    T_EQ_INT(wait_plan(&e, d, 1001, "AAL1", PLAN2), 0);
    T_ASSERT(store_fp_get(d, 1001, "AAL1", &fp) == 0 && fp.revision == 2);

    T_CASE("fsd plans: after logoff the plan stays; the next login relinks and announces it");
    logoff(&e, &p);
    T_ASSERT(store_fp_get(d, 1001, "AAL1", &fp) == 0 && fp.active_at >= now);
    login_pilot(&e, &p, "AAL1", 1001, 101);
    T_ASSERT(tc_expect(&e, &atc, "#APAAL1:", NULL, 0) == 0);
    T_ASSERT(tc_expect(&e, &atc, "$FPAAL1:*A:" PLAN2, NULL, 0) == 0);
    tc_send(&e, &atc, "$CQEIDW_TWR:SERVER:FP:AAL1");
    T_ASSERT(tc_expect(&e, &atc, "$FPAAL1:*A:" PLAN2, NULL, 0) == 0);
    logoff(&e, &p);

    T_CASE("fsd plans: another account or another callsign gets none");
    login_pilot(&e, &q, "AAL1", 1002, 101);
    T_ASSERT(tc_none(&e, &atc, "$FPAAL1:"));
    tc_send(&e, &atc, "$CQEIDW_TWR:SERVER:FP:AAL1");
    T_ASSERT(tc_expect(&e, &atc, "$ERserver:EIDW_TWR:008:AAL1:", NULL, 0) == 0);
    logoff(&e, &q);
    T_ASSERT(store_fp_get(d, 1001, "AAL1", &fp) == 0 && strcmp(fp.plan, PLAN2) == 0);
    login_pilot(&e, &p, "AAL9", 1001, 101);
    T_ASSERT(tc_none(&e, &atc, "$FPAAL9:"));
    logoff(&e, &p);

    T_CASE("fsd plans: a prefiled plan relinks; an expired one does not");
    memset(&fp, 0, sizeof fp);
    fp.cid = 1001;
    memcpy(fp.callsign, "AAL3", 5);
    memcpy(fp.plan, PLAN1, sizeof PLAN1);
    T_EQ_INT(store_fp_put(d, &fp, now), 0);
    memcpy(fp.callsign, "AAL4", 5);
    T_EQ_INT(store_fp_put(d, &fp, now - 2 * 86400), 0);
    login_pilot(&e, &p, "AAL3", 1001, 101);
    T_ASSERT(tc_expect(&e, &atc, "$FPAAL3:*A:" PLAN1, NULL, 0) == 0);
    logoff(&e, &p);
    T_ASSERT(store_fp_get(d, 1001, "AAL3", &fp) == 0 && fp.session_id != 0);
    login_pilot(&e, &p, "AAL4", 1001, 101);
    T_ASSERT(tc_none(&e, &atc, "$FPAAL4:"));
    logoff(&e, &p);

    T_CASE("fsd plans: a flood of refiling is relayed in full; the store keeps the last");
    login_pilot(&e, &p, "AAL5", 1001, 101);
    for (i = 0; i < 20; i++) {
        snprintf(line, sizeof line, "$FPAAL5:*A:I:B738:450:EIDW:1800:0:35000:KJFK:5:0:6:30:KBOS:rev%d:ROUTE", i);
        tc_send(&e, &p, line);
    }
    T_ASSERT(tc_expect(&e, &atc, "$FPAAL5:*A:I:B738:450:EIDW:1800:0:35000:KJFK:5:0:6:30:KBOS:rev19:ROUTE", NULL, 0) ==
             0);
    pump(&e, 20);
    /* At most the burst went to the store while connected ... */
    T_ASSERT(store_fp_get(d, 1001, "AAL5", &fp) == 0 && fp.revision <= 11);
    /* ... and the latest is written when the session ends. */
    logoff(&e, &p);
    T_EQ_INT(wait_plan(&e, d, 1001, "AAL5", "I:B738:450:EIDW:1800:0:35000:KJFK:5:0:6:30:KBOS:rev19:ROUTE"), 0);

    tc_close(&atc);
    env_stop(&e);
    store_close(d);
}
