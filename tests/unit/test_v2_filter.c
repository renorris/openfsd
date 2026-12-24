/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 sender filter, demand and tiers, the server validator, the per-tier
 * forwarding decision, and the filter conformance traces in
 * tests/fixtures/v2/motion/filter.tsv (bit for bit). */
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "suites.h"
#include "v2_vectors.h"

#include "v2/filter.h"
#include "v2/motion.h"

static unsigned long long g_rng = 0x9E3779B97F4A7C15ull;

static unsigned long long rnd64(void)
{
    g_rng ^= g_rng >> 12;
    g_rng ^= g_rng << 25;
    g_rng ^= g_rng >> 27;
    return g_rng * 2685821657736338717ull;
}

static int32_t rnd_range(int32_t lo, int32_t hi)
{
    return (int32_t)((int64_t)lo + (int64_t)(rnd64() % (unsigned long long)((int64_t)hi - lo + 1)));
}

/* An airborne state at 37.5 N 122 W, 3 km, heading north at 100 m/s. */
static void airborne(v2_motion *m, uint32_t t0)
{
    memset(m, 0, sizeof *m);
    m->t0 = t0;
    m->kind = V2_MODEL_LINEAR;
    m->lat = 1564137712u;
    m->lon = 3414534965u;
    m->alt = 300000;
    m->vn = 10000;
    m->disc.lights = V2_LIGHT_NAV | V2_LIGHT_BEACON;
    m->disc.engines = 3;
    m->disc.xpdr_code = 01200;
    m->disc.xpdr_mode = V2_XPDR_MODE_C;
}

/* The truth at t of an aircraft following ref's model exactly (rates kept). */
static void follow(const v2_motion *ref, uint32_t t, v2_motion *out)
{
    v2_pose p;
    v2_model(ref, t, &p);
    *out = *ref;
    out->t0 = t;
    out->lat = p.lat;
    out->lon = p.lon;
    out->alt = p.alt;
    out->hdg = p.hdg;
    out->pitch = p.pitch;
    out->bank = p.bank;
    out->vn = p.vn;
    out->ve = p.ve;
    out->vu = p.vu;
}

/* One frame through the filter; commits with the next seq when it sends. */
static unsigned frame(v2_filter *f, const v2_motion *truth, uint16_t *seq, v2_motion *sent)
{
    v2_motion out;
    unsigned why = v2_filter_step(f, truth, &out);
    if (why) {
        out.seq = (*seq)++;
        T_ASSERT(v2_motion_valid(&out));
        v2_filter_commit(f, &out);
        if (sent != NULL)
            *sent = out;
    }
    return why;
}

/* ---- demand and tiers --------------------------------------------------------- */

static void test_demand(void)
{
    v2_demand d, e;
    int t;

    T_CASE("v2 demand defaults per tier");
    v2_demand_default(V2_TIER_A, 0, &d);
    T_EQ_INT(d.tier, V2_TIER_A);
    T_EQ_INT(d.ceiling_mhz, 30000);
    T_EQ_INT(d.pos_cm, 15); /* floor */
    T_EQ_INT(d.att, 156);   /* 15 cm at a 10 m lever: 15 * 10430 / 1000 */
    T_EQ_INT(d.refresh_ms, 15000);
    T_EQ_INT(d.flags, 0);
    v2_demand_default(V2_TIER_A, 20000, &d); /* 200 m: 2 mrad = 40 cm */
    T_EQ_INT(d.pos_cm, 40);
    T_EQ_INT(d.att, 417);
    v2_demand_default(V2_TIER_A, 7499, &d); /* 14.998 cm rounds to 15 */
    T_EQ_INT(d.pos_cm, 15);
    v2_demand_default(V2_TIER_A, 92599, &d); /* cap 1 m */
    T_EQ_INT(d.pos_cm, 100);
    T_EQ_INT(d.att, 1043);
    v2_demand_default(V2_TIER_A, 0xffffffffu, &d); /* no overflow */
    T_EQ_INT(d.pos_cm, 100);
    v2_demand_default(V2_TIER_B, 12345, &d);
    T_EQ_INT(d.ceiling_mhz, 10000);
    T_EQ_INT(d.pos_cm, 200);
    T_EQ_INT(d.att, 2086);
    T_EQ_INT(d.onset_rate, 2913);
    v2_demand_default(V2_TIER_C, 0, &d);
    T_EQ_INT(d.ceiling_mhz, 4000);
    T_EQ_INT(d.pos_cm, 800);
    T_EQ_INT(d.att, 8344);
    v2_demand_default(V2_TIER_D, 0, &d);
    T_EQ_INT(d.ceiling_mhz, 1000);
    T_EQ_INT(d.pos_cm, 2500);
    T_EQ_INT(d.att, 1820);
    T_EQ_INT(d.flags, V2_DF_HEADING_ONLY);
    T_EQ_INT(d.refresh_ms, 30000);
    v2_demand_default(V2_TIER_E, 0, &d);
    T_EQ_INT(d.ceiling_mhz, 500);
    T_EQ_INT(d.pos_cm, 10000);
    T_EQ_INT(d.flags, V2_DF_HEADING_ONLY);
    T_EQ_INT(d.refresh_ms, 60000);
    v2_demand_default(V2_TIER_NOBODY, 0, &d);
    T_EQ_INT(d.tier, V2_TIER_NOBODY);
    T_EQ_INT(d.ceiling_mhz, 100);
    T_EQ_INT(d.pos_cm, 50000);
    T_EQ_INT(d.att, 0);
    T_EQ_INT(d.onset_rate, 0);
    T_EQ_INT(d.onset_acc, 0);
    for (t = V2_TIER_A; t <= V2_TIER_NOBODY; t++) {
        v2_demand_default(t, 50000, &d);
        T_ASSERT(v2_demand_valid(&d));
        T_EQ_INT(d.tier, t);
    }
    v2_demand_default(-1, 0, &d);
    T_EQ_INT(d.tier, V2_TIER_A);
    v2_demand_default(V2_TIER_ATC, 0, &d);
    T_EQ_INT(d.tier, V2_TIER_A);
    /* every tier is coarser than the one before */
    for (t = V2_TIER_B; t <= V2_TIER_NOBODY; t++) {
        v2_demand_default(t - 1, 92599, &d);
        v2_demand_default(t, 92599, &e);
        T_ASSERT(e.pos_cm > d.pos_cm && e.ceiling_mhz < d.ceiling_mhz);
    }

    T_CASE("v2 demand of an ATC scope");
    v2_demand_atc(1000, 5000, 4000, &d);
    T_EQ_INT(d.tier, V2_TIER_ATC);
    T_EQ_INT(d.ceiling_mhz, 1000);
    T_EQ_INT(d.pos_cm, 2500);
    T_EQ_INT(d.refresh_ms, 4000);
    T_EQ_INT(d.att, 0);
    T_EQ_INT(d.onset_rate, 0);
    T_ASSERT(v2_demand_valid(&d));
    v2_demand_atc(0, 0, 0, &d); /* clamps */
    T_EQ_INT(d.ceiling_mhz, 1);
    T_EQ_INT(d.pos_cm, 1000);
    T_EQ_INT(d.refresh_ms, V2_REFRESH_MIN_MS);
    T_ASSERT(v2_demand_valid(&d));
    v2_demand_atc(0xffffffffu, 0xffffffffu, 0xffffffffu, &d);
    T_EQ_INT(d.ceiling_mhz, V2_CEILING_MAX_MHZ);
    T_EQ_INT(d.pos_cm, V2_POS_BUDGET_MAX_CM);
    T_EQ_INT(d.refresh_ms, V2_REFRESH_MAX_MS);
    T_ASSERT(v2_demand_valid(&d));

    T_CASE("v2 demand validation bounds");
    v2_demand_default(V2_TIER_B, 0, &d);
    T_ASSERT(v2_demand_valid(&d));
    e = d;
    e.tier = V2_TIER_COUNT;
    T_ASSERT(!v2_demand_valid(&e));
    e = d;
    e.tier = V2_TIER_CUSTOM;
    T_ASSERT(v2_demand_valid(&e));
    e = d;
    e.flags = 0x02;
    T_ASSERT(!v2_demand_valid(&e));
    e = d;
    e.ceiling_mhz = 0;
    T_ASSERT(!v2_demand_valid(&e));
    e.ceiling_mhz = V2_CEILING_MAX_MHZ;
    T_ASSERT(v2_demand_valid(&e));
    e.ceiling_mhz = V2_CEILING_MAX_MHZ + 1;
    T_ASSERT(!v2_demand_valid(&e));
    e = d;
    e.pos_cm = 0;
    T_ASSERT(!v2_demand_valid(&e));
    e.pos_cm = V2_POS_BUDGET_MAX_CM;
    T_ASSERT(v2_demand_valid(&e));
    e.pos_cm = V2_POS_BUDGET_MAX_CM + 1;
    T_ASSERT(!v2_demand_valid(&e));
    e = d;
    e.att = 32768;
    T_ASSERT(v2_demand_valid(&e));
    e.att = 32769;
    T_ASSERT(!v2_demand_valid(&e));
    e = d;
    e.onset_rate = (uint32_t)V2_RATE_MAX + 1;
    T_ASSERT(!v2_demand_valid(&e));
    e = d;
    e.onset_acc = (uint32_t)V2_ACC_MAX + 1;
    T_ASSERT(!v2_demand_valid(&e));
    e = d;
    e.refresh_ms = V2_REFRESH_MIN_MS - 1;
    T_ASSERT(!v2_demand_valid(&e));
    e.refresh_ms = V2_REFRESH_MAX_MS + 1;
    T_ASSERT(!v2_demand_valid(&e));

    T_CASE("v2 demand merge takes the tighter field by field");
    v2_demand_default(V2_TIER_A, 20000, &d);
    v2_demand_default(V2_TIER_D, 0, &e);
    v2_demand_merge(&e, &d);
    T_EQ_INT(e.tier, V2_TIER_A);
    T_EQ_INT(e.ceiling_mhz, 30000);
    T_EQ_INT(e.pos_cm, 40);
    T_EQ_INT(e.att, 417); /* full attitude wins over heading only */
    T_EQ_INT(e.flags, 0);
    T_EQ_INT(e.onset_rate, 1456);
    T_EQ_INT(e.refresh_ms, 15000);
    {
        v2_demand atc, far;
        v2_demand_atc(1000, 2000, 5000, &atc);
        v2_demand_default(V2_TIER_E, 0, &far);
        v2_demand_merge(&atc, &far); /* onset 0 = off: the other one's applies */
        T_EQ_INT(atc.onset_rate, 23302);
        T_EQ_INT(atc.att, 1820);
        T_EQ_INT(atc.flags, V2_DF_HEADING_ONLY);
        T_EQ_INT(atc.refresh_ms, 5000);
        T_EQ_INT(atc.pos_cm, 1000);
        T_EQ_INT(atc.tier, V2_TIER_E);
        v2_demand_default(V2_TIER_D, 0, &far);
        v2_demand_merge(&atc, &far); /* both heading only: min */
        T_EQ_INT(atc.flags, V2_DF_HEADING_ONLY);
        T_EQ_INT(atc.att, 1820);
        v2_demand_default(V2_TIER_E, 0, &far);
        v2_demand_atc(1000, 2000, 5000, &atc);
        v2_demand_merge(&far, &atc); /* a heading-only, b none: keeps a's */
        T_EQ_INT(far.flags, V2_DF_HEADING_ONLY);
        T_EQ_INT(far.att, 1820);
        v2_demand_default(V2_TIER_B, 0, &far);
        v2_demand_default(V2_TIER_C, 0, &atc);
        v2_demand_merge(&atc, &far); /* both full: min */
        T_EQ_INT(atc.att, 2086);
        T_EQ_INT(atc.flags, 0);
        T_ASSERT(v2_demand_valid(&atc));
    }

    T_CASE("v2 demand change detection (20% on position)");
    v2_demand_default(V2_TIER_A, 25000, &d); /* 50 cm */
    e = d;
    T_ASSERT(!v2_demand_changed(&d, &e));
    e.pos_cm = 60;
    T_ASSERT(!v2_demand_changed(&d, &e));
    e.pos_cm = 61;
    T_ASSERT(v2_demand_changed(&d, &e));
    e.pos_cm = 40;
    T_ASSERT(!v2_demand_changed(&d, &e));
    e.pos_cm = 39;
    T_ASSERT(v2_demand_changed(&d, &e));
    e = d;
    e.att++;
    T_ASSERT(v2_demand_changed(&d, &e));
    e = d;
    e.ceiling_mhz = 10000;
    T_ASSERT(v2_demand_changed(&d, &e));
    e = d;
    e.refresh_ms++;
    T_ASSERT(v2_demand_changed(&d, &e));
    e = d;
    e.tier = V2_TIER_B;
    T_ASSERT(v2_demand_changed(&d, &e));
    e = d;
    e.flags = V2_DF_HEADING_ONLY;
    T_ASSERT(v2_demand_changed(&d, &e));
    e = d;
    e.onset_acc = 1;
    T_ASSERT(v2_demand_changed(&d, &e));
    d.pos_cm = V2_POS_BUDGET_MAX_CM;
    e = d;
    e.pos_cm = 1;
    T_ASSERT(v2_demand_changed(&d, &e));
    T_ASSERT(v2_demand_changed(&e, &d));
}

static void test_tiers(void)
{
    int i;
    T_CASE("v2 tier edges");
    T_EQ_INT(V2_TIER_EDGE_CM[0], 92600);
    T_EQ_INT(V2_TIER_EDGE_CM[4], 9260000);
    T_EQ_INT(v2_tier_select(0, 0, V2_TIER_NOBODY), V2_TIER_A);
    T_EQ_INT(v2_tier_select(92599, 0, V2_TIER_NOBODY), V2_TIER_A);
    T_EQ_INT(v2_tier_select(92600, 0, V2_TIER_NOBODY), V2_TIER_B);
    T_EQ_INT(v2_tier_select(370399, 0, V2_TIER_NOBODY), V2_TIER_B);
    T_EQ_INT(v2_tier_select(370400, 0, V2_TIER_NOBODY), V2_TIER_C);
    T_EQ_INT(v2_tier_select(926000, 0, V2_TIER_NOBODY), V2_TIER_D);
    T_EQ_INT(v2_tier_select(2778000, 0, V2_TIER_NOBODY), V2_TIER_E);
    T_EQ_INT(v2_tier_select(9259999, 0, V2_TIER_NOBODY), V2_TIER_E);
    T_EQ_INT(v2_tier_select(9260000, 0, V2_TIER_NOBODY), V2_TIER_NOBODY);
    T_EQ_INT(v2_tier_select(0xffffffffu, 0, V2_TIER_NOBODY), V2_TIER_NOBODY);
    T_EQ_INT(v2_tier_select(100, 0, 99), V2_TIER_A); /* unknown current */
    T_EQ_INT(v2_tier_select(9300000, 0, -5), V2_TIER_NOBODY);

    T_CASE("v2 tier hysteresis outward only");
    T_EQ_INT(v2_tier_select(92600, 0, V2_TIER_A), V2_TIER_A);
    T_EQ_INT(v2_tier_select(101859, 0, V2_TIER_A), V2_TIER_A); /* under edge + 10% */
    T_EQ_INT(v2_tier_select(101860, 0, V2_TIER_A), V2_TIER_B);
    T_EQ_INT(v2_tier_select(10185999, 0, V2_TIER_E), V2_TIER_E);
    T_EQ_INT(v2_tier_select(10186000, 0, V2_TIER_E), V2_TIER_NOBODY);
    T_EQ_INT(v2_tier_select(5000000, 0, V2_TIER_A), V2_TIER_E); /* far jump */
    T_EQ_INT(v2_tier_select(50000, 0, V2_TIER_E), V2_TIER_A);   /* closer: at once */
    T_EQ_INT(v2_tier_select(380000, 0, V2_TIER_B), V2_TIER_B);
    T_EQ_INT(v2_tier_select(380000, 0, V2_TIER_C), V2_TIER_C);

    T_CASE("v2 tier promotion of closing traffic");
    /* 1 km, closing at 50 m/s: 500 m in 10 s, crosses 926 m: A */
    T_EQ_INT(v2_tier_select(100000, 5000, V2_TIER_NOBODY), V2_TIER_A);
    T_EQ_INT(v2_tier_select(100000, 700, V2_TIER_NOBODY), V2_TIER_B); /* 70 m in 10 s: no */
    T_EQ_INT(v2_tier_select(100000, -5000, V2_TIER_NOBODY), V2_TIER_B); /* opening */
    T_EQ_INT(v2_tier_select(50000, 100000, V2_TIER_NOBODY), V2_TIER_A); /* already A */
    T_EQ_INT(v2_tier_select(400000, 2000000, V2_TIER_NOBODY), V2_TIER_B); /* one tier only */
    T_EQ_INT(v2_tier_select(9300000, 10000, V2_TIER_NOBODY), V2_TIER_E);
    T_EQ_INT(v2_tier_select(0xffffffffu, INT32_MAX, V2_TIER_NOBODY), V2_TIER_E); /* no overflow */

    T_CASE("v2 tier select is stable under small motion");
    {
        int cur = V2_TIER_NOBODY, changes = 0;
        for (i = 0; i < 2000; i++) {
            /* hovering around the A/B edge with 3% noise */
            uint32_t dist = (uint32_t)(92600 + rnd_range(-2700, 2700));
            int t = v2_tier_select(dist, 0, cur);
            if (t != cur)
                changes++;
            cur = t;
        }
        T_ASSERT(changes <= 1);
    }
}

/* ---- the sender filter ---------------------------------------------------------- */

static void test_filter_basics(void)
{
    v2_filter f;
    v2_filter_params p;
    v2_motion ref, truth, out, sent;
    v2_demand d;
    unsigned why;
    uint16_t seq = 1;
    uint32_t t, last = 0;
    int sends;

    T_CASE("v2 filter params defaults");
    v2_filter_params_default(&p);
    T_EQ_INT(p.yaw_deadband, 728);
    T_EQ_INT(p.rate_deadband, 1456);
    T_EQ_INT(p.acc_deadband, 20);
    T_EQ_INT(p.still_enter_cms, 15);
    T_EQ_INT(p.still_exit_cms, 26);
    T_EQ_INT(p.still_ms, 1000);
    T_EQ_INT(p.creep_cm, 20);
    T_EQ_INT(p.static_refresh_ms, 30000);
    T_EQ_INT(p.lookahead_ms, 100);
    T_EQ_INT(p.trigger_pct, 100);
    T_EQ_INT(p.teleport_hold_ms, 2000);
    v2_filter_init(&f, NULL);
    T_EQ_INT(f.d.tier, V2_TIER_A);
    T_EQ_INT(f.d.pos_cm, 15);
    T_EQ_INT(f.p.lookahead_ms, 100);
    p.lookahead_ms = 50;
    v2_filter_init(&f, &p);
    T_EQ_INT(f.p.lookahead_ms, 50);

    T_CASE("v2 filter: first frame sends, and keeps firing until committed");
    v2_filter_init(&f, NULL);
    airborne(&ref, 1000);
    why = v2_filter_step(&f, &ref, &out);
    T_EQ_INT(why, V2_TRIG_FIRST);
    T_EQ_INT(out.kind, V2_MODEL_LINEAR);
    T_EQ_INT(out.lat, ref.lat);
    follow(&ref, 1033, &truth);
    why = v2_filter_step(&f, &truth, &out);
    T_ASSERT(why & V2_TRIG_FIRST);
    T_EQ_INT(out.t0, 1033);
    out.seq = seq++;
    v2_filter_commit(&f, &out);
    T_EQ_INT(f.last_send, 1033);

    T_CASE("v2 filter: a perfectly predicted flight sends only refreshes");
    sends = 0;
    for (t = 1066; t < 1033 + 40000; t += 33) {
        follow(&ref, t, &truth);
        why = frame(&f, &truth, &seq, &sent);
        if (why) {
            sends++;
            T_EQ_INT(why, V2_TRIG_REFRESH);
            T_ASSERT(t - last >= 15000 || last == 0);
            last = t;
        }
    }
    T_EQ_INT(sends, 2); /* at 15 s and 30 s */

    T_CASE("v2 filter: simplest model, deadbands");
    v2_filter_init(&f, NULL);
    airborne(&truth, 0);
    truth.yaw_rate = 727; /* under 0.5 deg/s */
    truth.roll_rate = 1455;
    truth.pitch_rate = -1455;
    truth.acc_along = 19;
    truth.acc_vert = -19;
    T_ASSERT(v2_filter_step(&f, &truth, &out) != 0);
    T_EQ_INT(out.kind, V2_MODEL_LINEAR);
    T_ASSERT(out.yaw_rate == 0 && out.roll_rate == 0 && out.pitch_rate == 0 && out.acc_along == 0 &&
             out.acc_vert == 0);
    truth.yaw_rate = -728;
    v2_filter_step(&f, &truth, &out);
    T_EQ_INT(out.kind, V2_MODEL_TURN);
    T_EQ_INT(out.yaw_rate, -728);
    T_EQ_INT(out.roll_rate, 0);
    truth.roll_rate = 1456;
    v2_filter_step(&f, &truth, &out);
    T_EQ_INT(out.kind, V2_MODEL_FULL);
    T_EQ_INT(out.roll_rate, 1456);
    T_EQ_INT(out.pitch_rate, 0);
    T_EQ_INT(out.acc_along, 0);
    truth.roll_rate = 0;
    truth.acc_vert = 20;
    v2_filter_step(&f, &truth, &out);
    T_EQ_INT(out.kind, V2_MODEL_FULL);
    T_EQ_INT(out.acc_vert, 20);
    truth.flags = V2_MF_ON_GROUND; /* vertical ignored on the ground */
    truth.vu = 50;
    v2_filter_step(&f, &truth, &out);
    T_EQ_INT(out.kind, V2_MODEL_TURN);
    T_EQ_INT(out.acc_vert, 0);
    T_EQ_INT(out.vu, 0);
    T_EQ_INT(out.flags, V2_MF_ON_GROUND);
    T_ASSERT(v2_motion_valid(&out));

    T_CASE("v2 filter: onset");
    v2_filter_init(&f, NULL);
    seq = 1;
    airborne(&ref, 5000);
    frame(&f, &ref, &seq, NULL);
    follow(&ref, 5033, &truth);
    truth.yaw_rate = 1456 + 1; /* exceeds tier A onset (1 deg/s) */
    why = frame(&f, &truth, &seq, &sent);
    T_EQ_INT(why, V2_TRIG_ONSET);
    T_EQ_INT(sent.kind, V2_MODEL_TURN);
    follow(&sent, 5066, &truth);
    T_EQ_INT(frame(&f, &truth, &seq, NULL), 0); /* the model has the rate now */
    follow(&sent, 5099, &truth);
    truth.yaw_rate = 0; /* rolled out: the model's rate is now wrong */
    why = frame(&f, &truth, &seq, &sent);
    T_ASSERT(why & V2_TRIG_ONSET);
    T_EQ_INT(sent.kind, V2_MODEL_LINEAR);
    follow(&sent, 5132, &truth);
    truth.acc_along = 31; /* > 30 cm/s^2 */
    T_EQ_INT(frame(&f, &truth, &seq, &sent), V2_TRIG_ONSET);
    T_EQ_INT(sent.kind, V2_MODEL_FULL);
    /* the acceleration expires after 1 s: the filter renews it a lookahead
     * before receivers stop applying it */
    {
        uint32_t fired = 0;
        for (t = 5165; t < 7000; t += 33) {
            follow(&sent, t, &truth);
            truth.acc_along = 31;
            if (frame(&f, &truth, &seq, &sent) != 0) {
                fired = t;
                break;
            }
        }
        T_ASSERT(fired >= 5132 + 1000 - 100 && fired <= 5132 + 1000);
    }
    /* onset off: no onset trigger at all */
    v2_filter_init(&f, NULL);
    v2_demand_default(V2_TIER_NOBODY, 0, &d);
    v2_filter_set_demand(&f, &d);
    seq = 1;
    airborne(&ref, 0);
    frame(&f, &ref, &seq, NULL);
    follow(&ref, 33, &truth);
    truth.yaw_rate = V2_RATE_MAX;
    truth.acc_along = V2_ACC_MAX;
    T_EQ_INT(frame(&f, &truth, &seq, NULL), 0);
    /* vertical acceleration onset is ignored on the ground */
    v2_filter_init(&f, NULL);
    seq = 1;
    airborne(&ref, 0);
    ref.flags = V2_MF_ON_GROUND;
    ref.vn = 1000;
    frame(&f, &ref, &seq, &sent);
    follow(&sent, 33, &truth);
    truth.acc_vert = 500;
    T_EQ_INT(frame(&f, &truth, &seq, NULL), 0);

    T_CASE("v2 filter: divergence");
    v2_filter_init(&f, NULL);
    seq = 1;
    airborne(&ref, 0);
    frame(&f, &ref, &seq, &sent);
    follow(&sent, 33, &truth);
    {
        v2_pose p0;
        v2_pose_of(&truth, &p0);
        v2_pose_shift(&p0, 0, 16, 0); /* 16 cm east, budget 15 */
        truth.lat = p0.lat;
        truth.lon = p0.lon;
    }
    T_EQ_INT(frame(&f, &truth, &seq, &sent), V2_TRIG_DIVERGE);
    follow(&sent, 66, &truth);
    truth.bank = (int16_t)(truth.bank + 157); /* attitude over 156 */
    T_EQ_INT(frame(&f, &truth, &seq, &sent), V2_TRIG_DIVERGE);
    follow(&sent, 99, &truth);
    truth.bank = (int16_t)(truth.bank + 156); /* at the budget: not over */
    T_EQ_INT(frame(&f, &truth, &seq, NULL), 0);
    /* heading-only tiers ignore bank and pitch */
    v2_filter_init(&f, NULL);
    v2_demand_default(V2_TIER_D, 0, &d);
    v2_filter_set_demand(&f, &d);
    seq = 1;
    frame(&f, &ref, &seq, &sent);
    follow(&sent, 900, &truth); /* tier D: 1 Hz, a slot opens after 0.8 s */
    truth.bank = 8000;
    truth.pitch = -8000;
    T_EQ_INT(frame(&f, &truth, &seq, NULL), 0);
    truth.hdg = 1821;
    T_EQ_INT(frame(&f, &truth, &seq, NULL), V2_TRIG_DIVERGE);
    /* no slot yet: the reason waits (pending) and fires when one opens */
    v2_filter_init(&f, NULL);
    v2_filter_set_demand(&f, &d);
    seq = 1;
    frame(&f, &ref, &seq, &sent);
    follow(&sent, 100, &truth);
    truth.hdg = 1821;
    T_EQ_INT(v2_filter_step(&f, &truth, &truth), 0);
    follow(&sent, 700, &truth);
    T_EQ_INT(frame(&f, &truth, &seq, NULL), 0);
    follow(&sent, 800, &truth); /* back on track, but the divergence is owed */
    T_EQ_INT(frame(&f, &truth, &seq, NULL), V2_TRIG_DIVERGE);
    /* trigger_pct scales the budgets */
    v2_filter_params_default(&p);
    p.trigger_pct = 50;
    v2_filter_init(&f, &p);
    seq = 1;
    frame(&f, &ref, &seq, &sent);
    follow(&sent, 33, &truth);
    {
        v2_pose p0;
        v2_pose_of(&truth, &p0);
        v2_pose_shift(&p0, 9, 0, 0); /* 9 cm > 50% of 15 */
        truth.lat = p0.lat;
    }
    T_EQ_INT(frame(&f, &truth, &seq, NULL), V2_TRIG_DIVERGE);
}

static void test_filter_lookahead(void)
{
    v2_filter f;
    v2_motion ref, truth;
    uint16_t seq = 1;
    unsigned why = 0;
    int k;
    uint32_t err_at = 0;

    T_CASE("v2 filter: lookahead fires before the error reaches the budget");
    v2_filter_init(&f, NULL);
    airborne(&ref, 0);
    frame(&f, &ref, &seq, NULL);
    for (k = 1; k < 60; k++) {
        v2_pose p0;
        uint32_t t = (uint32_t)k * 25u;
        follow(&ref, t, &truth);
        v2_pose_of(&truth, &p0);
        v2_pose_shift(&p0, 0, 2 * k, 0); /* drifting east at 80 cm/s */
        truth.lat = p0.lat;
        truth.lon = p0.lon;
        why = frame(&f, &truth, &seq, NULL);
        if (why) {
            err_at = (uint32_t)(2 * k);
            break;
        }
    }
    T_EQ_INT(why, V2_TRIG_LOOKAHEAD);
    T_ASSERT(err_at > 0 && err_at <= 15);

    T_CASE("v2 filter: a constant offset does not look ahead");
    v2_filter_init(&f, NULL);
    seq = 1;
    frame(&f, &ref, &seq, NULL);
    why = 0;
    for (k = 1; k < 120; k++) {
        v2_pose p0;
        follow(&ref, (uint32_t)k * 25u, &truth);
        v2_pose_of(&truth, &p0);
        v2_pose_shift(&p0, 0, 12, 0);
        truth.lat = p0.lat;
        truth.lon = p0.lon;
        why |= frame(&f, &truth, &seq, NULL);
    }
    T_EQ_INT(why, 0);
}

static void test_filter_discrete(void)
{
    v2_filter f;
    v2_motion ref, truth, sent;
    uint16_t seq = 1;
    unsigned why;
    uint32_t t;

    T_CASE("v2 filter: discrete changes");
    v2_filter_init(&f, NULL);
    airborne(&ref, 0);
    frame(&f, &ref, &seq, &sent);
    follow(&sent, 33, &truth);
    truth.disc.lights |= V2_LIGHT_LANDING;
    T_EQ_INT(frame(&f, &truth, &seq, &sent), V2_TRIG_DISCRETE);
    T_EQ_INT(sent.disc.lights, V2_LIGHT_NAV | V2_LIGHT_BEACON | V2_LIGHT_LANDING);
    follow(&sent, 66, &truth);
    T_EQ_INT(frame(&f, &truth, &seq, NULL), 0);
    truth.disc.xpdr_code = 07700;
    T_EQ_INT(frame(&f, &truth, &seq, &sent), V2_TRIG_DISCRETE);
    follow(&sent, 99, &truth);
    truth.disc.xpdr_mode = V2_XPDR_IDENT;
    T_EQ_INT(frame(&f, &truth, &seq, &sent), V2_TRIG_DISCRETE);
    follow(&sent, 132, &truth);
    truth.disc.flaps = 15;
    T_EQ_INT(frame(&f, &truth, &seq, &sent), V2_TRIG_DISCRETE);
    follow(&sent, 165, &truth);
    truth.disc.config = V2_CFG_GEAR_DOWN;
    T_EQ_INT(frame(&f, &truth, &seq, &sent), V2_TRIG_DISCRETE);
    follow(&sent, 198, &truth);
    truth.disc.engines = 1;
    T_EQ_INT(frame(&f, &truth, &seq, &sent), V2_TRIG_DISCRETE);
    follow(&sent, 231, &truth);
    truth.flags = V2_MF_ON_GROUND; /* touchdown */
    truth.vu = 0;
    why = frame(&f, &truth, &seq, &sent);
    T_ASSERT(why & V2_TRIG_DISCRETE);
    T_EQ_INT(sent.flags, V2_MF_ON_GROUND);

    T_CASE("v2 filter: teleport flag rides for 2 s");
    follow(&sent, 264, &truth);
    truth.flags = V2_MF_ON_GROUND | V2_MF_TELEPORT;
    why = frame(&f, &truth, &seq, &sent);
    T_ASSERT(why & V2_TRIG_DISCRETE);
    T_ASSERT(sent.flags & V2_MF_TELEPORT);
    truth.flags = V2_MF_ON_GROUND;
    for (t = 297; t < 3000; t += 33) {
        v2_motion o;
        v2_pose p0;
        follow(&sent, t, &truth);
        truth.flags = V2_MF_ON_GROUND;
        v2_pose_of(&truth, &p0);
        v2_pose_shift(&p0, 100, 0, 0); /* force a send every frame */
        truth.lat = p0.lat;
        why = v2_filter_step(&f, &truth, &o);
        if (why) {
            o.seq = seq++;
            v2_filter_commit(&f, &o);
            sent = o;
            if (t < 264 + 2000)
                T_ASSERT(o.flags & V2_MF_TELEPORT);
            else
                T_ASSERT(!(o.flags & V2_MF_TELEPORT));
        }
    }
}

/* ---- a filter in front of the real validator ---- */

typedef struct {
    v2_filter f;
    v2_validator v;
    uint32_t t, rng;
    uint16_t seq;
    unsigned sent, marked, refused[V2_VAL_JUMP + 1];
    int thrown_out, silent;
    struct {
        v2_motion m;
        int used, lost;
    } way[8]; /* sent, outcome not known yet: it comes 4 frames later */
} pair;

static void pair_init(pair *p, int tier, uint32_t seed)
{
    v2_demand d;
    memset(p, 0, sizeof *p);
    v2_filter_init(&p->f, NULL);
    v2_demand_default(tier, 0, &d);
    v2_filter_set_demand(&p->f, &d);
    v2_validator_init(&p->v, d.ceiling_mhz);
    p->rng = seed;
    p->t = 1000000u;
}

static uint32_t pair_rand(pair *p, uint32_t n) { return (p->rng = p->rng * 1664525u + 1013904223u) / 65536u % n; }

static void pair_demand(pair *p, int tier)
{
    v2_demand d;
    v2_demand_default(tier, 50000, &d);
    v2_filter_set_demand(&p->f, &d);
    v2_validator_set_ceiling(&p->v, d.ceiling_mhz, p->t);
}

/* One frame of truth, 33 ms after the last one; lost: what is sent does not
 * get there. The trigger reasons. */
static unsigned pair_frame(pair *p, v2_motion *truth, int lost)
{
    v2_motion out;
    unsigned why, i;
    p->t += 33;
    truth->t0 = p->t;
    for (i = 0; i < 8; i++) {
        if (!p->way[i].used || p->t - p->way[i].m.t0 < 4u * 33u)
            continue;
        p->way[i].used = 0;
        if (!p->way[i].lost && !p->silent)
            v2_filter_arrived(&p->f, &p->way[i].m);
        else if (!p->way[i].lost)
            continue;
        else if (p->way[i].m.seq == p->seq)
            v2_filter_lost(&p->f);
    }
    why = v2_filter_step(&p->f, truth, &out);
    if (!why)
        return 0;
    out.seq = ++p->seq;
    v2_filter_commit(&p->f, &out);
    p->sent++;
    p->marked += (out.flags & V2_MF_TELEPORT) != 0;
    p->way[p->seq % 8u].used = 1;
    p->way[p->seq % 8u].lost = lost;
    p->way[p->seq % 8u].m = out;
    if (!lost) {
        int bad = 0;
        p->refused[v2_validate(&p->v, &out, p->t + 40, &bad)]++;
        p->thrown_out |= bad;
    }
    return why;
}

/* Moves truth on for a frame at rate times its speed. */
static void moved(v2_motion *truth, double rate)
{
    v2_pose p;
    v2_pose_of(truth, &p);
    v2_pose_shift(&p, (int32_t)(truth->vn * 0.033 * rate), (int32_t)(truth->ve * 0.033 * rate),
                  (int32_t)(truth->vu * 0.033 * rate));
    truth->lat = p.lat;
    truth->lon = p.lon;
    truth->alt = p.alt;
}

static void test_filter_jumps(void)
{
    static const int TIERS[] = {V2_TIER_A, V2_TIER_C, V2_TIER_E, V2_TIER_NOBODY};
    pair p;
    v2_motion truth;
    unsigned i, k, told;

    T_CASE("v2 filter: what the validator would refuse as a jump is marked, however long it has to wait");
    for (i = 0; i < 4; i++)
        for (told = 0; told < 2; told++)
            for (k = 0; k < 6; k++) { /* up, down, far; the same on the ground: there the height does not count */
                unsigned t, before, after;
                pair_init(&p, TIERS[i], i);
                airborne(&truth, 0);
                truth.alt = 500000;
                if (k >= 3) {
                    truth.flags = V2_MF_ON_GROUND;
                    truth.vn = 700;
                }
                for (t = 0; t < 200; t++) {
                    moved(&truth, 1.0);
                    (void)pair_frame(&p, &truth, 0);
                }
                before = p.sent;
                T_EQ_INT((int)p.marked, 0);
                if (k % 3u == 2)
                    truth.lon += 5000000u;
                else
                    truth.alt += k % 3u ? -304800 : 304800;
                for (t = 0; t < 2400; t++) { /* 79 s: the refresh of the slowest is 60 s */
                    moved(&truth, 1.0);
                    truth.flags &= (uint8_t)~V2_MF_TELEPORT;
                    if (told && t == 0)
                        truth.flags |= V2_MF_TELEPORT;
                    (void)pair_frame(&p, &truth, 0);
                }
                after = p.sent - before;
                T_EQ_INT((int)(p.refused[V2_VAL_JUMP] + p.refused[V2_VAL_RATE]), 0);
                T_ASSERT(after >= 1u);
                if (told || k < 3 || k == 5)
                    T_ASSERT(p.marked >= (after > 1u ? 2u : 1u));
                before = p.marked;
                for (t = 0; t < 2400; t++) {
                    moved(&truth, 1.0);
                    (void)pair_frame(&p, &truth, 0);
                }
                T_EQ_INT((int)p.marked, (int)before); /* and then no more */
            }

    T_CASE("v2 filter: a mark whose update was lost is owed again");
    for (i = 0; i < 4; i++) {
        unsigned t, lost = 0;
        pair_init(&p, TIERS[i], i);
        airborne(&truth, 0);
        for (t = 0; t < 9000; t++) {
            unsigned was = p.marked;
            moved(&truth, 1.0);
            truth.flags = t == 700 || t == 4000 ? V2_MF_TELEPORT : 0u;
            if (t == 700 || t == 4000 || t == 4100) /* the last one is not told */
                truth.alt += 304800;
            (void)pair_frame(&p, &truth, t >= 700 && lost < 2u);
            lost += t >= 700 && p.marked > was;
        }
        T_ASSERT(lost >= 2u);
        T_EQ_INT((int)(p.refused[V2_VAL_JUMP] + p.refused[V2_VAL_RATE]), 0);
    }

    T_CASE("v2 filter: a new run of the sender, elsewhere, and its first updates are lost");
    for (i = 0; i < 4; i++) {
        unsigned t, lost = 0;
        pair_init(&p, TIERS[i], i);
        airborne(&truth, 0);
        for (t = 0; t < 1000; t++) {
            moved(&truth, 1.0);
            (void)pair_frame(&p, &truth, 0);
        }
        v2_filter_init(&p.f, NULL);
        pair_demand(&p, TIERS[i]);
        v2_filter_elsewhere(&p.f);
        memset(p.way, 0, sizeof p.way);
        truth.lon += 5000000u;
        for (t = 0; t < 6000; t++) {
            unsigned was = p.sent;
            moved(&truth, 1.0);
            (void)pair_frame(&p, &truth, t < 100u); /* longer than the 2 s */
            lost += t < 100u ? p.sent - was : 0u;
        }
        T_ASSERT(lost >= 4u);
        T_EQ_INT((int)p.refused[V2_VAL_JUMP], 0);
    }

    T_CASE("v2 filter: a destination that does not say what arrived");
    for (i = 0; i < 4; i++) {
        unsigned t;
        pair_init(&p, TIERS[i], i);
        p.silent = 1;
        airborne(&truth, 0);
        for (t = 0; t < 9000; t++) {
            moved(&truth, 1.0);
            if (t % 1000u == 999u)
                truth.alt += t % 2000u == 999u ? 304800 : -304800;
            (void)pair_frame(&p, &truth, 0);
        }
        T_EQ_INT((int)(p.refused[V2_VAL_JUMP] + p.refused[V2_VAL_RATE]), 0);
    }

    T_CASE("v2 filter: lost updates go again at once, and never faster than the ceiling allows");
    for (i = 0; i < 3; i++) {
        unsigned t, wait = 0, longest = 0, lost = 0;
        pair_init(&p, TIERS[i], i);
        airborne(&truth, 0);
        for (t = 0; t < 9000; t++) {
            unsigned was = p.sent, lose = (p.sent / 2u) % 2u; /* two get there, two do not */
            truth.lat += t % 2u ? 40000u : 0u;
            truth.lat -= t % 2u ? 0u : 40000u; /* wants to send all the time */
            wait = p.f.have_sent && !p.f.have_last ? wait + 1u : 0u;
            longest = wait > longest ? wait : longest;
            (void)pair_frame(&p, &truth, (int)lose);
            lost += lose && p.sent > was;
        }
        T_ASSERT(lost > 20u && longest <= 1u);
        T_EQ_INT((int)p.refused[V2_VAL_RATE], 0);
    }

    T_CASE("v2 filter: whatever a simulator does, the validator refuses nothing");
    for (i = 0; i < 60; i++) {
        double rate = 1.0;
        unsigned t, stands = 0, lossy = i % 3u == 2u;
        pair_init(&p, V2_TIER_A, 1000u + i);
        airborne(&truth, 0);
        for (t = 0; t < 18000; t++) { /* 10 min */
            if (pair_rand(&p, 300) == 0)
                switch (pair_rand(&p, 10)) {
                case 0: truth.alt = (int32_t)pair_rand(&p, 60000) * 20; break;
                case 1: truth.lat += pair_rand(&p, 60000) * 1000u; break;
                case 2: truth.lon -= pair_rand(&p, 60000) * 500u; break;
                case 3: rate = (double)(1u << pair_rand(&p, 5)); break; /* 1 to 16 */
                case 4: rate = 1.0; break;
                case 5: stands = pair_rand(&p, 400); break; /* and does not say so */
                case 6: truth.flags ^= V2_MF_PAUSED; break;
                case 7: truth.flags ^= V2_MF_ON_GROUND; break;
                case 8:
                    truth.vn = (int32_t)pair_rand(&p, 50000) - 25000;
                    truth.ve = (int32_t)pair_rand(&p, 50000) - 25000;
                    truth.vu = (int32_t)pair_rand(&p, 20000) - 10000; /* 20000 ft/min and more */
                    truth.yaw_rate = (int32_t)pair_rand(&p, 40000) - 20000;
                    break;
                default: pair_demand(&p, (int)pair_rand(&p, V2_TIER_COUNT)); break;
                }
            if (stands)
                stands--;
            else if (!(truth.flags & V2_MF_PAUSED))
                moved(&truth, rate);
            truth.alt = truth.alt < -100000 ? -100000 : truth.alt > 5000000 ? 5000000 : truth.alt;
            (void)pair_frame(&p, &truth, lossy && pair_rand(&p, 10) == 0);
        }
        T_ASSERT(p.sent > 10u && !p.thrown_out);
        /* Where updates are lost, one may be refused before the sender knows. Never a series. */
        T_ASSERT(p.refused[V2_VAL_JUMP] <= (lossy ? 2u : 0u));
        T_EQ_INT((int)p.refused[V2_VAL_RATE], 0);
        T_EQ_INT((int)(p.refused[V2_VAL_RANGE] + p.refused[V2_VAL_TIME] + p.refused[V2_VAL_STALE]), 0);
    }
}

static void test_filter_static(void)
{
    v2_filter f;
    v2_motion park, truth, sent;
    uint16_t seq = 1;
    unsigned why;
    uint32_t t, entered = 0;
    int sends;

    T_CASE("v2 filter: STATIC entry after 1 s stopped");
    v2_filter_init(&f, NULL);
    airborne(&park, 0);
    park.flags = V2_MF_ON_GROUND;
    park.alt = 1200;
    park.vn = 10; /* 0.2 kt: still */
    frame(&f, &park, &seq, &sent);
    T_EQ_INT(sent.kind, V2_MODEL_LINEAR);
    for (t = 33; t < 2000; t += 33) {
        truth = park;
        truth.t0 = t;
        why = frame(&f, &truth, &seq, &sent);
        if (why & V2_TRIG_STATIC) {
            entered = t;
            T_EQ_INT(sent.kind, V2_MODEL_STATIC);
            T_EQ_INT(sent.vn, 0);
            break;
        }
    }
    T_ASSERT(entered >= 1000 && entered <= 1033);

    T_CASE("v2 filter: STATIC refreshes every 30 s with the frozen pose");
    sends = 0;
    for (t = entered + 33; t < entered + 61000; t += 33) {
        truth = park;
        truth.t0 = t;
        truth.hdg = (uint16_t)(t & 3u); /* sim jitter under the budgets */
        why = frame(&f, &truth, &seq, &sent);
        if (why) {
            sends++;
            T_EQ_INT(why, V2_TRIG_REFRESH);
            T_EQ_INT(sent.kind, V2_MODEL_STATIC);
            T_EQ_INT(sent.lat, park.lat);
            T_EQ_INT(sent.hdg, park.hdg); /* repeats the frozen pose */
        }
    }
    T_EQ_INT(sends, 2);

    T_CASE("v2 filter: STATIC exit on speed, rates, creep");
    {
        v2_filter g = f;
        uint16_t s2 = seq;
        truth = park;
        truth.t0 = t;
        truth.vn = 27; /* > 0.5 kt */
        why = frame(&g, &truth, &s2, &sent);
        T_ASSERT(why & V2_TRIG_STATIC);
        T_EQ_INT(sent.kind, V2_MODEL_LINEAR);
        g = f;
        truth.vn = 20; /* between enter and exit: stays */
        T_EQ_INT(frame(&g, &truth, &s2, NULL), 0);
        truth.vn = 0;
        truth.yaw_rate = 800;
        g = f;
        why = frame(&g, &truth, &s2, &sent);
        T_ASSERT(why & V2_TRIG_STATIC);
        T_EQ_INT(sent.kind, V2_MODEL_TURN);
        truth.yaw_rate = 0;
        {
            v2_pose p0;
            v2_demand db;
            /* creep: the 15 cm budget of tier A is below the 20 cm default */
            v2_pose_of(&park, &p0);
            v2_pose_shift(&p0, 14, 0, 0);
            truth.lat = p0.lat;
            g = f;
            T_EQ_INT(frame(&g, &truth, &s2, NULL), 0);
            v2_pose_of(&park, &p0);
            v2_pose_shift(&p0, 16, 0, 0);
            truth.lat = p0.lat;
            g = f;
            T_ASSERT(frame(&g, &truth, &s2, NULL) & V2_TRIG_STATIC);
            /* with a larger budget the 20 cm default applies */
            v2_demand_default(V2_TIER_B, 0, &db);
            v2_pose_of(&park, &p0);
            v2_pose_shift(&p0, 19, 0, 0);
            truth.lat = p0.lat;
            g = f;
            v2_filter_set_demand(&g, &db);
            T_EQ_INT(frame(&g, &truth, &s2, NULL), 0);
            v2_pose_of(&park, &p0);
            v2_pose_shift(&p0, 21, 0, 0);
            truth.lat = p0.lat;
            g = f;
            v2_filter_set_demand(&g, &db);
            T_ASSERT(frame(&g, &truth, &s2, NULL) & V2_TRIG_STATIC);
        }
        truth = park;
        truth.t0 = t;
        truth.flags = 0; /* airborne */
        g = f;
        why = frame(&g, &truth, &s2, &sent);
        T_ASSERT(why & V2_TRIG_STATIC);
        T_ASSERT(why & V2_TRIG_DISCRETE);
    }

    T_CASE("v2 filter: paused is STATIC at once, unpause leaves");
    v2_filter_init(&f, NULL);
    seq = 1;
    airborne(&truth, 0);
    frame(&f, &truth, &seq, &sent);
    truth.t0 = 33;
    truth.flags = V2_MF_PAUSED;
    why = frame(&f, &truth, &seq, &sent);
    T_ASSERT(why & V2_TRIG_STATIC);
    T_ASSERT(why & V2_TRIG_DISCRETE);
    T_EQ_INT(sent.kind, V2_MODEL_STATIC);
    T_EQ_INT(sent.flags, V2_MF_PAUSED);
    T_EQ_INT(sent.vn, 0);
    truth.t0 = 66;
    T_EQ_INT(frame(&f, &truth, &seq, NULL), 0);
    truth.t0 = 99;
    truth.flags = 0;
    why = frame(&f, &truth, &seq, &sent);
    T_ASSERT(why & V2_TRIG_STATIC);
    T_EQ_INT(sent.kind, V2_MODEL_LINEAR);
    T_EQ_INT(sent.vn, 10000);

    T_CASE("v2 filter: interrupted stillness restarts the timer");
    v2_filter_init(&f, NULL);
    seq = 1;
    frame(&f, &park, &seq, NULL);
    entered = 0;
    for (t = 33; t < 3000; t += 33) {
        truth = park;
        truth.t0 = t;
        if (t > 500 && t < 540)
            truth.vn = 16; /* one frame over the entry speed */
        if (frame(&f, &truth, &seq, NULL) & V2_TRIG_STATIC) {
            entered = t;
            break;
        }
    }
    T_ASSERT(entered >= 1500 && entered <= 1600);
}

static void test_filter_ceiling(void)
{
    int run;
    T_CASE("v2 filter: rate ceiling slots");
    {
        v2_filter f;
        v2_demand d;
        v2_motion ref, truth;
        uint16_t seq = 1;
        uint32_t t, prev = 0;
        int sends = 0, k = 0;
        v2_filter_init(&f, NULL);
        v2_demand_default(V2_TIER_A, 0, &d);
        d.ceiling_mhz = 1000;
        v2_filter_set_demand(&f, &d);
        airborne(&ref, 0);
        for (t = 0; t < 10000; t += 25, k++) {
            v2_pose p0;
            follow(&ref, t, &truth);
            v2_pose_of(&truth, &p0);
            v2_pose_shift(&p0, (k & 1) ? 100 : -100, 0, 0);
            truth.lat = p0.lat;
            if (frame(&f, &truth, &seq, NULL)) {
                if (sends > 0)
                    T_ASSERT(t - prev >= 800);
                prev = t;
                sends++;
            }
        }
        T_ASSERT(sends >= 10 && sends <= 11);
    }

    T_CASE("v2 filter output is never rate-limited by the validator");
    for (run = 0; run < 60; run++) {
        v2_filter f;
        v2_validator v;
        v2_demand d;
        v2_motion ref, truth, out;
        uint16_t seq = 1;
        uint32_t t = (uint32_t)rnd64();
        int k, rate_drops = 0, accepts = 0, disc = 0;
        v2_filter_init(&f, NULL);
        v2_demand_default(rnd_range(0, 5), (uint32_t)rnd_range(0, 100000), &d);
        d.ceiling_mhz = (uint32_t)rnd_range(100, 60000);
        v2_filter_set_demand(&f, &d);
        v2_validator_init(&v, d.ceiling_mhz);
        airborne(&ref, t);
        for (k = 0; k < 400; k++) {
            v2_pose p0;
            unsigned why;
            t += (uint32_t)rnd_range(1, 60);
            follow(&ref, t, &truth);
            v2_pose_of(&truth, &p0);
            v2_pose_shift(&p0, rnd_range(-3000, 3000), rnd_range(-3000, 3000), 0);
            truth.lat = p0.lat;
            truth.lon = p0.lon;
            if (rnd_range(0, 9) == 0)
                truth.disc.lights ^= V2_LIGHT_STROBE;
            why = v2_filter_step(&f, &truth, &out);
            if (why) {
                v2_val_result r;
                out.seq = seq++;
                v2_filter_commit(&f, &out);
                r = v2_validate(&v, &out, t + (uint32_t)rnd_range(0, 50), &disc);
                if (r == V2_VAL_RATE)
                    rate_drops++;
                if (r == V2_VAL_ACCEPT)
                    accepts++;
            }
        }
        T_EQ_INT(rate_drops, 0);
        T_EQ_INT(disc, 0);
        T_ASSERT(accepts > 0);
    }
}

static void test_filter_wrap(void)
{
    v2_filter f;
    v2_motion ref, truth;
    uint16_t seq = 1;
    uint32_t t = 0xffffc000u; /* 16.4 s before the wrap */
    int k, sends = 0;
    T_CASE("v2 filter across the 32-bit time wrap");
    v2_filter_init(&f, NULL);
    airborne(&ref, t);
    for (k = 0; k < 1600; k++, t += 25) { /* 40 s */
        follow(&ref, t, &truth);
        if (frame(&f, &truth, &seq, NULL))
            sends++;
    }
    T_EQ_INT(sends, 3); /* first, then refreshes at 15 s (before the wrap) and 30 s (after) */
}

/* ---- validator ------------------------------------------------------------------- */

static void test_validator(void)
{
    v2_validator v;
    v2_motion m;
    int disc = -1, i;
    uint32_t now = 50000;

    T_CASE("v2 validator: accept, stale, time window, range");
    v2_validator_init(&v, 30000);
    airborne(&m, now);
    m.seq = 10;
    T_EQ_INT(v2_validate(&v, &m, now, &disc), V2_VAL_ACCEPT);
    T_EQ_INT(disc, 0);
    T_EQ_INT(v2_validate(&v, &m, now + 40, NULL), V2_VAL_STALE); /* same seq */
    m.seq = 9;
    T_EQ_INT(v2_validate(&v, &m, now + 40, NULL), V2_VAL_STALE);
    m.seq = 11;
    m.t0 = now - 1; /* newer seq, older t0 */
    T_EQ_INT(v2_validate(&v, &m, now + 40, NULL), V2_VAL_STALE);
    m.t0 = now + 40 + 101;
    T_EQ_INT(v2_validate(&v, &m, now + 40, NULL), V2_VAL_TIME);
    m.t0 = now + 40 + 100;
    T_EQ_INT(v2_validate(&v, &m, now + 40, NULL), V2_VAL_ACCEPT);
    m.seq = 12;
    m.t0 = now + 140;
    T_EQ_INT(v2_validate(&v, &m, now + 140 + 2001, NULL), V2_VAL_TIME);
    m.t0 = now + 2141;
    T_EQ_INT(v2_validate(&v, &m, now + 2141 + 2000, NULL), V2_VAL_ACCEPT);
    m.seq = 13;
    m.t0 = now + 4200;
    m.kind = 7;
    T_EQ_INT(v2_validate(&v, &m, now + 4200, NULL), V2_VAL_RANGE);
    m.kind = V2_MODEL_LINEAR;
    m.yaw_rate = 5; /* not canonical for LINEAR */
    T_EQ_INT(v2_validate(&v, &m, now + 4200, NULL), V2_VAL_RANGE);
    m.yaw_rate = 0;
    m.flags = V2_MF_PAUSED; /* paused needs STATIC */
    T_EQ_INT(v2_validate(&v, &m, now + 4200, NULL), V2_VAL_RANGE);
    m.flags = 0;
    T_EQ_INT(v2_validate(&v, &m, now + 4200, NULL), V2_VAL_ACCEPT);
    /* seq wrap is newer */
    m.seq = 65535;
    m.t0 = now + 4300;
    T_EQ_INT(v2_validate(&v, &m, now + 4300, NULL), V2_VAL_STALE); /* 65535 - 13 < 0 in serial terms */

    T_CASE("v2 validator: seq wraps");
    v2_validator_init(&v, 30000);
    airborne(&m, 100);
    m.seq = 65534;
    T_EQ_INT(v2_validate(&v, &m, 100, NULL), V2_VAL_ACCEPT);
    m.seq = 1;
    m.t0 = 200;
    T_EQ_INT(v2_validate(&v, &m, 200, NULL), V2_VAL_ACCEPT);

    T_CASE("v2 validator: token bucket, burst 2");
    v2_validator_init(&v, 1000); /* 1 Hz */
    airborne(&m, 1000);
    for (i = 0; i < 3; i++) {
        m.seq = (uint16_t)(i + 1);
        m.t0 = 1000u + (uint32_t)i;
        T_EQ_INT(v2_validate(&v, &m, m.t0, NULL), i < 2 ? V2_VAL_ACCEPT : V2_VAL_RATE);
    }
    m.seq = 4;
    m.t0 = 1000 + 999;
    T_EQ_INT(v2_validate(&v, &m, m.t0, NULL), V2_VAL_RATE); /* 0.998 + ... not yet a token */
    m.t0 = 1000 + 1002;
    T_EQ_INT(v2_validate(&v, &m, m.t0, NULL), V2_VAL_ACCEPT);
    m.seq = 5;
    m.t0 = 1000 + 1500;
    T_EQ_INT(v2_validate(&v, &m, m.t0, NULL), V2_VAL_RATE);
    m.t0 = 1000 + 2010;
    T_EQ_INT(v2_validate(&v, &m, m.t0, NULL), V2_VAL_ACCEPT);
    /* long idle refills to 2, not more */
    m.seq = 6;
    m.t0 = 100000;
    T_EQ_INT(v2_validate(&v, &m, m.t0, NULL), V2_VAL_ACCEPT);
    m.seq = 7;
    m.t0 = 100001;
    T_EQ_INT(v2_validate(&v, &m, m.t0, NULL), V2_VAL_ACCEPT);
    m.seq = 8;
    m.t0 = 100002;
    T_EQ_INT(v2_validate(&v, &m, m.t0, NULL), V2_VAL_RATE);

    T_CASE("v2 validator: a lowered ceiling has a 2 s grace");
    v2_validator_init(&v, 10000); /* 10 Hz */
    airborne(&m, 0);
    m.seq = 1;
    T_EQ_INT(v2_validate(&v, &m, 0, NULL), V2_VAL_ACCEPT);
    v2_validator_set_ceiling(&v, 1000, 0);
    for (i = 1; i <= 15; i++) { /* 10 Hz for 1.5 s still accepted */
        m.seq = (uint16_t)(i + 1);
        m.t0 = (uint32_t)i * 100u;
        T_EQ_INT(v2_validate(&v, &m, m.t0, NULL), V2_VAL_ACCEPT);
    }
    {
        int acc = 0;
        for (i = 26; i <= 60; i++) { /* from 2.6 s on: 1 Hz */
            m.seq = (uint16_t)(i + 1);
            m.t0 = (uint32_t)i * 100u;
            if (v2_validate(&v, &m, m.t0, NULL) == V2_VAL_ACCEPT)
                acc++;
        }
        T_ASSERT(acc >= 3 && acc <= 6);
    }
    v2_validator_init(&v, 0);
    T_EQ_INT(v.ceiling_mhz, 1);
    v2_validator_set_ceiling(&v, 0, 0);
    T_EQ_INT(v.ceiling_mhz, 1);

    T_CASE("v2 validator: jumps need the teleport flag");
    v2_validator_init(&v, 30000);
    airborne(&m, 0);
    m.seq = 1;
    T_EQ_INT(v2_validate(&v, &m, 0, NULL), V2_VAL_ACCEPT);
    {
        v2_pose p0;
        v2_motion n;
        follow(&m, 1000, &n);
        n.seq = 2;
        v2_pose_of(&n, &p0);
        v2_pose_shift(&p0, 21400, 0, 0); /* allowance at 1 s: 200 m + 15 m */
        n.lat = p0.lat;
        T_EQ_INT(v2_validate(&v, &n, 1000, NULL), V2_VAL_ACCEPT);
        follow(&n, 2000, &n);
        n.seq = 3;
        v2_pose_of(&n, &p0);
        v2_pose_shift(&p0, 21600, 0, 0);
        n.lat = p0.lat;
        T_EQ_INT(v2_validate(&v, &n, 2000, NULL), V2_VAL_JUMP);
        n.flags = V2_MF_TELEPORT;
        T_EQ_INT(v2_validate(&v, &n, 2000, NULL), V2_VAL_ACCEPT);
        /* vertical counts in the air, not on the ground */
        follow(&n, 2100, &n);
        n.seq = 4;
        n.flags = 0;
        n.alt += 30000;
        T_EQ_INT(v2_validate(&v, &n, 2100, NULL), V2_VAL_JUMP);
        n.flags = V2_MF_ON_GROUND;
        n.vu = 0;
        T_EQ_INT(v2_validate(&v, &n, 2100, NULL), V2_VAL_ACCEPT);
        /* the allowance grows with the gap: 1.9 s, 254 m */
        n.flags = 0;
        follow(&n, 4000, &n);
        n.seq = 5;
        v2_pose_of(&n, &p0);
        v2_pose_shift(&p0, 25000, 0, 0);
        n.lat = p0.lat;
        T_EQ_INT(v2_validate(&v, &n, n.t0, NULL), V2_VAL_ACCEPT);
        follow(&n, 5900, &n);
        n.seq = 6;
        v2_pose_of(&n, &p0);
        v2_pose_shift(&p0, 25800, 0, 0);
        n.lat = p0.lat;
        T_EQ_INT(v2_validate(&v, &n, n.t0, NULL), V2_VAL_JUMP);
        /* and is capped at 50 km after a long silence */
        follow(&v.last, v.last.t0 + 400000u, &n);
        n.seq = 7;
        v2_pose_of(&n, &p0);
        v2_pose_shift(&p0, 4990000, 0, 0);
        n.lat = p0.lat;
        T_EQ_INT(v2_validate(&v, &n, n.t0, NULL), V2_VAL_ACCEPT);
        follow(&v.last, v.last.t0 + 400000u, &n);
        n.seq = 8;
        v2_pose_of(&n, &p0);
        v2_pose_shift(&p0, 5010000, 0, 0);
        n.lat = p0.lat;
        T_EQ_INT(v2_validate(&v, &n, n.t0, NULL), V2_VAL_JUMP);
    }

    T_CASE("v2 validator: persistent rejects disconnect, strikes decay");
    v2_validator_init(&v, 30000);
    airborne(&m, 0);
    m.kind = 9;
    for (i = 1; i <= 21; i++) {
        T_EQ_INT(v2_validate(&v, &m, 0, &disc), V2_VAL_RANGE);
        T_EQ_INT(disc, i > 20);
    }
    m.kind = V2_MODEL_LINEAR;
    m.seq = 1;
    m.t0 = 10000;
    T_EQ_INT(v2_validate(&v, &m, 10000, &disc), V2_VAL_ACCEPT);
    T_EQ_INT(disc, 0); /* 21000 - 10000 */
    /* stale updates are not strikes */
    for (i = 0; i < 40; i++)
        T_EQ_INT(v2_validate(&v, &m, 10000, &disc), V2_VAL_STALE);
    T_EQ_INT(disc, 0);
    T_EQ_INT(v.strikes, 11000);
}

/* ---- forwarding --------------------------------------------------------------------- */

static void test_forward(void)
{
    v2_motion view, in;
    v2_demand d;
    T_CASE("v2 forward check");
    v2_demand_default(V2_TIER_A, 50000, &d); /* 1 m */
    airborne(&view, 1000);
    T_EQ_INT(v2_forward_check(NULL, 0, &view, &d, 1000), V2_TRIG_FIRST);
    follow(&view, 2000, &in);
    in.seq = 1;
    T_EQ_INT(v2_forward_check(&view, 1000, &in, &d, 2000), 0);
    T_EQ_INT(v2_forward_check(&view, 1000, &in, &d, 1000 + 15000), V2_TRIG_REFRESH);
    in.disc.flaps = 5;
    T_EQ_INT(v2_forward_check(&view, 1000, &in, &d, 2000), V2_TRIG_DISCRETE);
    in.disc = view.disc;
    in.flags = V2_MF_TELEPORT;
    T_ASSERT(v2_forward_check(&view, 1000, &in, &d, 2000) & V2_TRIG_DISCRETE);
    in.flags = 0;
    {
        v2_motion st = in;
        st.kind = V2_MODEL_STATIC;
        st.vn = 0;
        T_ASSERT(v2_forward_check(&view, 1000, &st, &d, 2000) & V2_TRIG_STATIC);
    }
    {
        v2_pose p0;
        v2_motion off = in;
        v2_pose_of(&off, &p0);
        v2_pose_shift(&p0, 0, 105, 0);
        off.lon = p0.lon;
        T_EQ_INT(v2_forward_check(&view, 1000, &off, &d, 2000), V2_TRIG_DIVERGE);
    }
    /* a turn starting: same now, diverging later */
    in.kind = V2_MODEL_TURN;
    in.yaw_rate = V2_RATE_PER_DEG(3);
    T_EQ_INT(v2_forward_check(&view, 1000, &in, &d, 2000), V2_TRIG_DIVERGE);
    v2_demand_default(V2_TIER_E, 0, &d); /* 100 m: shows within 60 s */
    T_EQ_INT(v2_forward_check(&view, 1000, &in, &d, 2000), V2_TRIG_DIVERGE);
    d.refresh_ms = 2000; /* only 2 s ahead: ~10 m apart, within 100 m */
    T_EQ_INT(v2_forward_check(&view, 1000, &in, &d, 2000), 0);
    /* attitude: heading-only tiers ignore bank */
    v2_demand_default(V2_TIER_D, 0, &d);
    in = view;
    in.t0 = 1000;
    in.bank = 5000;
    T_EQ_INT(v2_forward_check(&view, 1000, &in, &d, 1000), 0);
    in.hdg = 1900;
    T_ASSERT(v2_forward_check(&view, 1000, &in, &d, 1000) & V2_TRIG_DIVERGE);
    v2_demand_default(V2_TIER_B, 0, &d);
    in.hdg = view.hdg;
    T_ASSERT(v2_forward_check(&view, 1000, &in, &d, 1000) & V2_TRIG_DIVERGE);
}

/* ---- conformance traces -------------------------------------------------------------- */

/* Every field but seq and the discrete block. */
static int same_motion(const v2_motion *a, const v2_motion *b)
{
    return a->t0 == b->t0 && a->kind == b->kind && a->flags == b->flags && a->lat == b->lat && a->lon == b->lon &&
           a->alt == b->alt && a->hdg == b->hdg && a->pitch == b->pitch && a->bank == b->bank && a->vn == b->vn &&
           a->ve == b->ve && a->vu == b->vu && a->yaw_rate == b->yaw_rate && a->acc_along == b->acc_along &&
           a->acc_vert == b->acc_vert && a->roll_rate == b->roll_rate && a->pitch_rate == b->pitch_rate;
}

static void test_vectors(void)
{
    char line[2048];
    FILE *fp = fopen("tests/fixtures/v2/motion/filter.tsv", "rb");
    v2_filter f;
    uint16_t seq = 1;
    int traces = 0, frames = 0, sends = 0, bad = 0, have = 0;
    T_CASE("v2 filter conformance traces (bit exact)");
    T_ASSERT(fp != NULL);
    if (fp == NULL)
        return;
    while (fgets(line, sizeof line, fp) != NULL) {
        int64_t c[64];
        int n;
        if (line[0] == '#' || line[0] == '\n')
            continue;
        n = v2_vec_fields(line, c, 64);
        if (strncmp(line, "trace-", 6) == 0) {
            v2_demand d;
            T_EQ_INT(n, 8);
            if (n != 8) {
                bad++;
                continue;
            }
            memset(&d, 0, sizeof d);
            d.tier = (uint8_t)c[0];
            d.flags = (uint8_t)c[1];
            d.ceiling_mhz = (uint32_t)c[2];
            d.pos_cm = (uint32_t)c[3];
            d.att = (uint32_t)c[4];
            d.onset_rate = (uint32_t)c[5];
            d.onset_acc = (uint32_t)c[6];
            d.refresh_ms = (uint32_t)c[7];
            T_ASSERT(v2_demand_valid(&d));
            v2_filter_init(&f, NULL);
            v2_filter_set_demand(&f, &d);
            seq = 1;
            traces++;
            have = 1;
        } else if (strncmp(line, "frame\t", 6) == 0 && have) {
            v2_motion truth, out;
            unsigned why;
            if (n != 25 && n != 25 + V2_VEC_MOTION_COLS) {
                bad++;
                continue;
            }
            v2_vec_motion(c, &truth);
            v2_vec_disc(c + 18, &truth.disc);
            why = v2_filter_step(&f, &truth, &out);
            frames++;
            if ((int64_t)why != c[24]) {
                if (bad++ < 5)
                    t_fail(__FILE__, __LINE__, "frame %d (t0 %u): reasons %u, want %lld", frames, truth.t0, why,
                           (long long)c[24]);
                continue;
            }
            if (why) {
                v2_motion want;
                sends++;
                if (n != 25 + V2_VEC_MOTION_COLS) {
                    bad++;
                    continue;
                }
                v2_vec_motion(c + 25, &want);
                want.disc = truth.disc;
                if (!same_motion(&want, &out)) {
                    if (bad++ < 5)
                        t_fail(__FILE__, __LINE__, "frame %d (t0 %u): sent state differs", frames, truth.t0);
                    continue;
                }
                out.seq = seq++;
                v2_filter_commit(&f, &out);
            }
        } else {
            bad++;
        }
    }
    fclose(fp);
    T_EQ_INT(bad, 0);
    T_ASSERT(traces >= 10);
    T_ASSERT(frames >= 2000);
    T_ASSERT(sends >= 100);
}

void suite_v2_filter(void)
{
    test_demand();
    test_tiers();
    test_filter_basics();
    test_filter_lookahead();
    test_filter_discrete();
    test_filter_jumps();
    test_filter_static();
    test_filter_ceiling();
    test_filter_wrap();
    test_validator();
    test_forward();
    test_vectors();
}
