/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The aircraft configuration: FSD's JSON <-> v2's discrete state. */
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "suites.h"
#include "v2/acconfig.h"

static int rd(const char *json, v2_acc *a) { return v2_acc_read(slice_cstr(json), a); }

/* The examples of docs/protocol.md, and what else clients send. */
static void test_read(void)
{
    v2_acc a, was;
    T_CASE("v2 aircraft configuration: reading");
    memset(&a, 0, sizeof a);
    T_EQ_INT(rd("{\"request\":\"full\"}", &a), V2_ACC_REQUEST);
    T_EQ_INT(rd("{\"config\":{\"is_full_data\":true,\"lights\":{\"strobe_on\":true,\"landing_on\":false,"
                "\"taxi_on\":false,\"beacon_on\":true,\"nav_on\":true,\"logo_on\":false},\"engines\":{\"1\":"
                "{\"on\":true,\"is_reversing\":false},\"2\":{\"on\":true,\"is_reversing\":true}},"
                "\"gear_down\":true,\"flaps_pct\":25,\"spoilers_out\":true,\"on_ground\":true,"
                "\"static_cg_height\":10.4399995803833}}",
                &a),
             V2_ACC_FULL);
    T_EQ_INT(a.lights, V2_LIGHT_STROBE | V2_LIGHT_BEACON | V2_LIGHT_NAV);
    T_EQ_INT(a.engines, 3);
    T_EQ_INT(a.reversing, 2);
    T_EQ_INT(a.gear_down, 1);
    T_EQ_INT(a.flaps, 25);
    T_EQ_INT(a.spoilers, 1);
    T_EQ_INT(a.on_ground, 1);
    /* a change leaves the rest alone */
    was = a;
    T_EQ_INT(rd("{\"config\":{\"flaps_pct\":10}}", &a), V2_ACC_CHANGE);
    was.flaps = 10;
    T_ASSERT(memcmp(&a, &was, sizeof a) == 0);
    T_EQ_INT(rd("{\"config\":{\"is_full_data\":false,\"lights\":{\"landing_on\":true,\"nav_on\":false}}}", &a),
             V2_ACC_CHANGE);
    T_EQ_INT(a.lights, V2_LIGHT_STROBE | V2_LIGHT_BEACON | V2_LIGHT_LANDING);
    T_EQ_INT(rd("{\"config\":{\"engines\":{\"2\":{\"is_reversing\":false}}}}", &a), V2_ACC_CHANGE);
    T_EQ_INT(a.engines, 3);
    T_EQ_INT(a.reversing, 0);
    T_EQ_INT(rd("{\"config\":{\"engines\":{\"8\":{\"on\":true},\"9\":{\"on\":true}}}}", &a), V2_ACC_CHANGE);
    T_EQ_INT(a.engines, 0x83);
    /* a full one: what it leaves out of lights and engines is off */
    T_EQ_INT(rd("{\"config\":{\"is_full_data\":true,\"engines\":{\"1\":{\"on\":true}}}}", &a), V2_ACC_FULL);
    T_EQ_INT(a.lights, 0);
    T_EQ_INT(a.engines, 1);
    T_EQ_INT(a.gear_down, 1);
    /* flaps out of range are the nearest value; null is not there */
    T_EQ_INT(rd("{\"config\":{\"flaps_pct\":101,\"gear_down\":null,\"lights\":null}}", &a), V2_ACC_CHANGE);
    T_EQ_INT(a.flaps, 100);
    T_EQ_INT(a.gear_down, 1);
    T_EQ_INT(rd("{\"config\":{\"flaps_pct\":-5}}", &a), V2_ACC_CHANGE);
    T_EQ_INT(a.flaps, 0);
    /* neither */
    was = a;
    T_EQ_INT(rd("{}", &a), V2_ACC_NOTHING);
    T_EQ_INT(rd("{\"request\":\"half\"}", &a), V2_ACC_NOTHING);
    T_EQ_INT(rd("{\"request\":1}", &a), V2_ACC_NOTHING);
    T_EQ_INT(rd("{\"config\":null}", &a), V2_ACC_NOTHING);
    T_EQ_INT(rd("{\"something\":{\"config\":{\"flaps_pct\":50}}}", &a), V2_ACC_NOTHING);
    T_ASSERT(memcmp(&a, &was, sizeof a) == 0);
}

static void test_refuse(void)
{
    static const char *const bad[] = {
        "", "{", "full", "[]", "\"config\"", "{\"config\":1}", "{\"config\":[]}", "{\"config\":{\"lights\":1}}",
        "{\"config\":{\"flaps_pct\":50,\"lights\":{\"nav_on\":1}}}",
        "{\"config\":{\"flaps_pct\":50,\"lights\":{\"nav_on\":\"true\"}}}",
        "{\"config\":{\"flaps_pct\":50,\"engines\":[true]}}",
        "{\"config\":{\"flaps_pct\":50,\"engines\":{\"1\":true}}}",
        "{\"config\":{\"flaps_pct\":50,\"engines\":{\"1\":{\"on\":{}}}}}",
        "{\"config\":{\"gear_down\":false,\"flaps_pct\":\"50\"}}",
        "{\"config\":{\"gear_down\":false,\"flaps_pct\":1e99}}",
        "{\"config\":{\"gear_down\":false,\"flaps_pct\":99999999999999999999999}}",
        "{\"config\":{\"flaps_pct\":50,\"is_full_data\":\"yes\"}}",
        "{\"config\":{\"flaps_pct\":50}}x",
    };
    char big[4096];
    size_t i, n;
    v2_acc a, was;
    T_CASE("v2 aircraft configuration: refused, and nothing changes");
    memset(&was, 0, sizeof was);
    was.lights = V2_LIGHT_NAV;
    was.gear_down = 1;
    was.flaps = 7;
    a = was;
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        T_EQ_INT(rd(bad[i], &a), -1);
        T_ASSERT(memcmp(&a, &was, sizeof a) == 0);
    }
    /* the size: V2_ACC_JSON_MAX is read, one more is not */
    n = (size_t)snprintf(big, sizeof big, "{\"config\":{\"flaps_pct\":9}}");
    memset(big + n, ' ', sizeof big - n);
    T_EQ_INT(v2_acc_read(slice_make(big, V2_ACC_JSON_MAX + 1u), &a), -1);
    T_EQ_INT(a.flaps, 7);
    T_EQ_INT(v2_acc_read(slice_make(big, V2_ACC_JSON_MAX), &a), V2_ACC_CHANGE);
    T_EQ_INT(a.flaps, 9);
    /* too many values */
    a = was;
    n = (size_t)snprintf(big, sizeof big, "{\"config\":{\"flaps_pct\":9,\"x\":[0");
    for (i = 0; i < V2_ACC_TOKENS; i++) {
        big[n++] = ',';
        big[n++] = '0';
    }
    memcpy(big + n, "]}}", 3);
    T_EQ_INT(v2_acc_read(slice_make(big, n + 3u), &a), -1);
    T_EQ_INT(a.flaps, 7);
}

static void test_write(void)
{
    static const char full[] =
        "{\"config\":{\"is_full_data\":true,\"lights\":{\"strobe_on\":true,\"landing_on\":false,\"taxi_on\":false,"
        "\"beacon_on\":true,\"nav_on\":true,\"logo_on\":false},\"engines\":{\"1\":{\"on\":true,\"is_reversing\":false},"
        "\"2\":{\"on\":true,\"is_reversing\":false},\"3\":{\"on\":false,\"is_reversing\":false},"
        "\"4\":{\"on\":false,\"is_reversing\":false}},\"gear_down\":true,\"flaps_pct\":15,\"spoilers_out\":false,"
        "\"on_ground\":true}}";
    v2_motion m;
    v2_acc a, was, back;
    v2_discrete d;
    buf b;
    int i, k;
    T_CASE("v2 aircraft configuration: writing");
    buf_init(&b, 4096);
    memset(&m, 0, sizeof m);
    m.flags = V2_MF_ON_GROUND;
    m.disc.lights = V2_LIGHT_STROBE | V2_LIGHT_BEACON | V2_LIGHT_NAV | V2_LIGHT_WING;
    m.disc.config = V2_CFG_GEAR_DOWN;
    m.disc.flaps = 15;
    m.disc.engines = 3;
    v2_acc_from_motion(&m, &a);
    T_EQ_INT(v2_acc_write(&b, &a, NULL), 1);
    T_EQ_MEM(b.p, b.len, full);
    /* changes: only what changed, lights and engines whole */
    was = a;
    buf_reset(&b);
    T_EQ_INT(v2_acc_write(&b, &a, &was), 0);
    T_EQ_INT(b.len, 0);
    a.lights ^= V2_LIGHT_WING; /* FSD has no word for it: no change */
    a.engines |= 0x80;         /* nor for an eighth engine */
    T_EQ_INT(v2_acc_write(&b, &a, &was), 0);
    T_EQ_INT(b.len, 0);
    a.lights |= V2_LIGHT_LANDING;
    T_EQ_INT(v2_acc_write(&b, &a, &was), 1);
    T_EQ_MEM(b.p, b.len,
             "{\"config\":{\"lights\":{\"strobe_on\":true,\"landing_on\":true,\"taxi_on\":false,\"beacon_on\":true,"
             "\"nav_on\":true,\"logo_on\":false}}}");
    was = a;
    m.disc.config = V2_CFG_SPOILERS | V2_CFG_REVERSERS;
    m.disc.lights = a.lights;
    m.disc.engines = 1;
    m.disc.flaps = 100;
    m.flags = 0;
    v2_acc_from_motion(&m, &a);
    buf_reset(&b);
    T_EQ_INT(v2_acc_write(&b, &a, &was), 1);
    T_EQ_MEM(b.p, b.len,
             "{\"config\":{\"engines\":{\"1\":{\"on\":true,\"is_reversing\":true},\"2\":{\"on\":false,"
             "\"is_reversing\":false},\"3\":{\"on\":false,\"is_reversing\":false},\"4\":{\"on\":false,"
             "\"is_reversing\":false}},\"gear_down\":false,\"flaps_pct\":100,\"spoilers_out\":true,"
             "\"on_ground\":false}}");

    T_CASE("v2 aircraft configuration: round trips");
    for (i = 0; i < 4096; i++) {
        v2_acc from;
        memset(&m, 0, sizeof m);
        m.disc.lights = (uint8_t)((i & 0x3f) | 0u);
        m.disc.config = (uint8_t)(i >> 6 & 7);
        m.disc.engines = (uint8_t)(i >> 9 & 7 ? i >> 9 & 7 : 8);
        m.disc.flaps = (uint8_t)(i % 101);
        m.disc.xpdr_code = 01234;
        m.flags = i & 1 ? V2_MF_ON_GROUND : 0;
        v2_acc_from_motion(&m, &a);
        /* all of it, onto something else */
        memset(&back, 0xff, sizeof back);
        back.gear_down = back.spoilers = back.on_ground = 1;
        back.flaps = 3;
        buf_reset(&b);
        T_EQ_INT(v2_acc_write(&b, &a, NULL), 1);
        T_ASSERT(b.len <= V2_ACC_WRITE_MAX);
        T_EQ_INT(v2_acc_read(slice_make(b.p, b.len), &back), V2_ACC_FULL);
        d = m.disc;
        memset(&d, 0, 4);
        d.xpdr_code = 01234;
        v2_acc_to_discrete(&back, &d);
        k = d.lights == m.disc.lights && d.config == m.disc.config && d.engines == m.disc.engines &&
            d.flaps == m.disc.flaps && d.xpdr_code == 01234 && back.on_ground == (i & 1);
        T_ASSERT(k);
        /* and as a change from another */
        memset(&m.disc, 0, sizeof m.disc);
        m.disc.lights = (uint8_t)(i * 7 & 0x3f);
        m.disc.engines = (uint8_t)(i * 5 & 15);
        v2_acc_from_motion(&m, &from);
        buf_reset(&b);
        k = v2_acc_write(&b, &a, &from);
        if (k == 1)
            T_EQ_INT(v2_acc_read(slice_make(b.p, b.len), &from), V2_ACC_CHANGE);
        T_ASSERT(memcmp(&from, &a, sizeof from) == 0);
    }
    buf_free(&b);
}

void suite_v2_acconfig(void)
{
    test_read();
    test_refuse();
    test_write();
}
