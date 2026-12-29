/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Who waits for the instructor, and since when: src/sweatbox/waits.c, case by case.
 * That nobody else stands for long is one of the checks after every step (sbx_check.c). */
#include <stdio.h>
#include <string.h>

#include "fms_fly.h"

static uint32_t now_s(const sbx_sim *s) { return s->st.ms / 1000u; }

/* It waits like that, since then; behind: "" nobody. */
#define WAITS(id, how, since, who)                               \
    do {                                                         \
        T_EQ_INT(play_at(s, (id))->waits, (how));                \
        T_EQ_INT((long long)play_at(s, (id))->waits_s, (since)); \
        T_EQ_STR(play_at(s, (id))->behind, (who));               \
    } while (0)
#define GOES(id) WAITS(id, SBX_WAITS_NO, 0, "")

/* Steps until it waits in some way: 1, or 0 after so many seconds. */
static int until_waits(sbx_sim *s, uint32_t id, int how, double secs)
{
    for (; secs > 0.0 && play_at(s, id)->waits != how; secs -= DT)
        play_step(s);
    return play_at(s, id)->waits == how;
}

static void on_the_ground(void)
{
    sbx_sim *s = play_start(31);
    uint32_t id = play_add(s, "i l j @101 A320"), t;
    T_CASE("parked: it does not wait");
    play_run(s, 5);
    GOES(id);

    T_CASE("pushed back: it waits for a taxi clearance");
    OK(id, "push");
    GOES(id);
    play_run(s, 3);
    GOES(id);
    UNTIL(id, SBX_ST_HOLD, 400);
    t = now_s(s);
    WAITS(id, SBX_WAITS_YOU, t, "");
    T_EQ_STR(play_at(s, id)->status, TE(sweatbox_status_ready_to_taxi));
    play_run(s, 40); /* since when, not how long */
    WAITS(id, SBX_WAITS_YOU, t, "");

    T_CASE("told to hold position: that was the instructor");
    OK(id, "taxi 28l");
    GOES(id); /* at once, not with the next step */
    play_run(s, 20);
    OK(id, "hold");
    GOES(id); /* it still rolls */
    UNTIL(id, SBX_ST_HOLD, 60);
    WAITS(id, SBX_WAITS_HELD, now_s(s), "");
    T_EQ_STR(play_at(s, id)->status, TE(sweatbox_status_holding));
    OK(id, "res");
    GOES(id);

    sbx_sim_delete_all(s);

    T_CASE("cleared for take-off, but it holds short of something else on the way there");
    id = play_add(s, "v s p @GA1 C172");
    OK(id, "taxi g1 m f b b7 28l hs f");
    OK(id, "cto");
    UNTIL(id, SBX_ST_HOLD_SHORT, 900);
    T_EQ_STR(play_at(s, id)->hold_short, "F");
    T_ASSERT(play_at(s, id)->cleared_takeoff);
    WAITS(id, SBX_WAITS_YOU, now_s(s), "");
    OK(id, "res"); /* and at 28L it does not stop any more */
    for (; s->st.ms < 3600000u && play_at(s, id)->on_ground; play_step(s))
        if (play_at(s, id)->waits != SBX_WAITS_NO)
            break;
    T_ASSERT(!play_at(s, id)->on_ground);
    sbx_sim_free(s);
}

static void at_the_runway(void)
{
    sbx_sim *s = play_start(32);
    uint32_t id = play_add(s, "v s p @GA1 C172"), t, back;
    OK(id, "taxi g1 m f b b7 28l");
    UNTIL(id, SBX_ST_HOLD_SHORT, 900);
    t = now_s(s);
    WAITS(id, SBX_WAITS_YOU, t, "");
    play_run(s, 21);

    T_CASE("lining up it goes; lined up without a clearance it waits");
    OK(id, "pos");
    GOES(id);
    T_ASSERT(until_waits(s, id, SBX_WAITS_YOU, 120));
    T_EQ_INT(play_at(s, id)->st, SBX_ST_POSITION);
    t = now_s(s);
    WAITS(id, SBX_WAITS_YOU, t, "");
    play_run(s, 30);

    T_CASE("back in time it waits since then");
    back = play_at(s, id)->waits_s;
    T_ASSERT(sbx_sim_rewind(s, 10) > 0);
    sbx_sim_set_paused(s, 0);
    WAITS(id, SBX_WAITS_YOU, back, "");

    T_CASE("cleared for take-off: no");
    OK(id, "cto");
    GOES(id);
    OK(id, "ctoc");
    WAITS(id, SBX_WAITS_YOU, now_s(s), "");
    OK(id, "cto");
    play_run(s, 5);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_TAKEOFF);
    OK(id, "ctoc"); /* it gives up */
    GOES(id);
    UNTIL(id, SBX_ST_POSITION, 60);
    WAITS(id, SBX_WAITS_YOU, now_s(s), "");
    OK(id, "ctomlt");
    GOES(id);

    T_CASE("a stop and go waits for \"go\", one with a time does not");
    OK(id, "sg");
    UNTIL(id, SBX_ST_STOPPED, 1500);
    WAITS(id, SBX_WAITS_YOU, now_s(s), "");
    OK(id, "go");
    GOES(id);
    OK(id, "sg 20");
    UNTIL(id, SBX_ST_STOPPED, 1500);
    GOES(id);
    OK(id, "fs");

    T_CASE("off the runway without a route");
    UNTIL(id, SBX_ST_CLEAR, 1800);
    t = now_s(s);
    WAITS(id, SBX_WAITS_YOU, t, "");
    play_run(s, 10);
    OK(id, "taxi @GA1");
    GOES(id);
    sbx_sim_free(s);
}

/* Two runways that cross, and a way off the first one behind the crossing. */
static const char crossing[] =
    "icao=XCRS\nmagnetic variation=0\nfield elevation=100\npattern elevation=1100\npattern size=1\n"
    "initial climb props=3000\ninitial climb jets=5000\nregistration=E\n"
    "[RUNWAY 9/27]\n53.0 -6.0\n53.0 -5.978\n53.0 -5.971\n53.0 -5.97\n"
    "[RUNWAY 18/36]\n53.01 -5.978\n53.0 -5.978\n52.99 -5.978\n"
    "[TAXIWAY Z]\n53.0 -5.971\n53.004 -5.971\n";

static void short_of_the_other(void)
{
    sbx_apt a;
    sbx_sim *s;
    uint32_t id;
    T_CASE("land and hold short: it waits on the runway");
    T_EQ_INT(sbx_apt_read(slice_cstr(crossing), &a, NULL), 0);
    s = play_start_on(&a, 3);
    id = play_add(s, "v s p 9 5 C172");
    OK(id, "lahso 36");
    play_run(s, 10);
    GOES(id);
    UNTIL(id, SBX_ST_STOPPED, 600);
    WAITS(id, SBX_WAITS_YOU, now_s(s), "");
    OK(id, "res");
    GOES(id);
    sbx_sim_free(s);
    sbx_apt_free(&a);
}

static void behind_others(void)
{
    sbx_sim *s = play_start(34);
    uint32_t b = play_add(s, "v s p @GA2 C152"), id = play_add(s, "v s p @GA1 C172"), t;
    ac *c, *o;
    T_CASE("behind one that is held: whom, and not the instructor");
    OK(b, "taxi g1 m f b b7 28l");
    play_run(s, 45);
    OK(b, "hold");
    OK(id, "taxi g1 m f b b7 28l");
    UNTIL(id, SBX_ST_FOLLOW, 200);
    t = now_s(s);
    WAITS(id, SBX_WAITS_BEHIND, t, play_at(s, b)->callsign);
    play_run(s, 60);
    WAITS(id, SBX_WAITS_BEHIND, t, play_at(s, b)->callsign);
    T_EQ_INT(play_at(s, b)->waits, SBX_WAITS_HELD);

    T_CASE("nose to nose: nobody goes on, so both wait for the instructor, since they stopped");
    c = sim_get(s, id);
    o = sim_get(s, b);
    c->wait_s = 5.0;
    c->behind = b;
    o->pub.st = SBX_ST_FOLLOW;
    o->behind = id;
    sim_waits(s);
    WAITS(id, SBX_WAITS_BEHIND, t, play_at(s, b)->callsign); /* that may still change */
    c->wait_s = 30.0;
    sim_waits(s);
    WAITS(id, SBX_WAITS_YOU, t, play_at(s, b)->callsign);

    T_CASE("behind a parked one");
    o->behind = 0;
    o->pub.st = SBX_ST_PARKED;
    sim_waits(s);
    WAITS(id, SBX_WAITS_YOU, t, play_at(s, b)->callsign);
    c->wait_s = 3.0;
    sim_waits(s);
    WAITS(id, SBX_WAITS_BEHIND, t, play_at(s, b)->callsign);
    sbx_sim_free(s);
}

/* Is there a way in which two really stand nose to nose? One taxiway, from both ends. */
static void nose_to_nose(void)
{
    sbx_sim *s = play_start(35);
    uint32_t a = play_add(s, "i l j @101 A320"), b;
    int both = 0;
    T_CASE("two that meet on a taxiway");
    OK(a, "taxi 28l");
    UNTIL(a, SBX_ST_HOLD_SHORT, 1500);
    OK(a, "taxi @101"); /* turns round, and back the way it came */
    b = play_add(s, "i l j @102 A320");
    OK(b, "taxi 28l");
    for (; s->st.ms < 3000000u && !both; play_step(s))
        both = play_at(s, a)->waits == SBX_WAITS_YOU && play_at(s, a)->st == SBX_ST_FOLLOW && play_at(s, b)->waits == SBX_WAITS_YOU &&
               play_at(s, b)->st == SBX_ST_FOLLOW;
    T_ASSERT(both);
    T_EQ_STR(play_at(s, a)->behind, play_at(s, b)->callsign);
    T_EQ_STR(play_at(s, b)->behind, play_at(s, a)->callsign);
    OK(a, "pass");
    play_run(s, 2);
    T_EQ_INT(play_at(s, a)->waits, SBX_WAITS_NO);
    sbx_sim_free(s);
}

static ac *in_the_air(sbx_sim *s, const char *fix, double brg, double nm, double alt, double hdg)
{
    return fly_ac(s, "A320", sbx_offset(fly_pt(s, fix).pos, brg, nm), alt, hdg, 400);
}

static void in_the_plan(void)
{
    sbx_sim *s = fly_world();
    ac *c = in_the_air(s, "LUMIX", 290, 30, 15000, 110);
    fms_answer said;
    uint32_t id = c->pub.id, t;
    T_CASE("circling where its arrival ends");
    memset(&said, 0, sizeof said);
    T_EQ_INT(fms_route(s, c, "LUMIX LUMI2R XXDB", NULL, NULL, &said), 0);
    T_EQ_INT(fms_as_filed(s, c, &said), 0);
    play_run(s, 5);
    GOES(id);
    T_ASSERT(until_waits(s, id, SBX_WAITS_YOU, 3600));
    c = sim_get(s, id);
    T_ASSERT(c->nav == NAV_FMS && c->fms.hold_n > 0);
    t = now_s(s);
    play_run(s, 400); /* round after round */
    WAITS(id, SBX_WAITS_YOU, t, "");
    OK(id, "app 28l");
    GOES(id);
    sbx_sim_free(s);

    T_CASE("an arrival that ends with a heading for vectors");
    s = fly_world();
    c = in_the_air(s, "BANOR", 60, 30, 12000, 240);
    id = c->pub.id;
    T_EQ_INT(fms_route(s, c, "BANOR BANO2K XXDB", NULL, NULL, &said), 0);
    T_EQ_INT(fms_as_filed(s, c, &said), 0);
    T_ASSERT(until_waits(s, id, SBX_WAITS_YOU, 3600));
    T_ASSERT((sim_get(s, id)->fms.told & FTOLD_WAITS) != 0);
    OK(id, "fh 270");
    GOES(id);
    play_run(s, 300); /* it was told that heading, however long it flies it */
    GOES(id);

    T_CASE("a hold it was told to fly: no");
    OK(id, "hfix BANOR");
    play_run(s, 900);
    T_ASSERT(sim_get(s, id)->fms.hold_n > 0);
    GOES(id);
    sbx_sim_free(s);
}

/* Around from an approach, and nobody says anything: it circles where the missed approach ends. */
static void after_going_around(void)
{
    sbx_sim *s = fly_world();
    ac *c = fly_ac(s, "A320", sbx_offset(fly_pt(s, "GERPA").pos, 20, 12), 5000, 200, 240);
    fms_answer said;
    uint32_t id = c->pub.id;
    T_CASE("circling where its missed approach ends");
    memset(&said, 0, sizeof said);
    T_EQ_INT(fms_route(s, c, "GERPA XXDB", NULL, NULL, &said), 0);
    T_EQ_INT(fms_approach(s, c, "I28L", "GERPA", 1, &said), 0);
    UNTIL(id, SBX_ST_FINAL, 1200);
    OK(id, "ga");
    GOES(id);
    T_ASSERT(until_waits(s, id, SBX_WAITS_YOU, 3600));
    c = sim_get(s, id);
    T_ASSERT(c->nav == NAV_FMS && c->fms.around && c->fms.hold_n > 0);
    OK(id, "app 28l");
    GOES(id);
    sbx_sim_free(s);
}

/* Beyond the last leg of a plan: on, as it flies. */
static void past_the_plan(void)
{
    sbx_sim *s = fly_world();
    ac *c = in_the_air(s, "LUMIX", 290, 20, 15000, 110);
    fdraft d;
    uint32_t id = c->pub.id;
    T_CASE("beyond the end of its flight plan");
    fdraft_init(&d, NULL);
    fly_leg(&d, SBX_PT_TF, "LUMIX", fly_pt(s, "LUMIX").pos);
    fly_plan(s, c, &d);
    play_run(s, 2);
    GOES(id);
    T_ASSERT(until_waits(s, id, SBX_WAITS_YOU, 900));
    T_ASSERT(sim_get(s, id)->nav == NAV_HEADING && sim_get(s, id)->fms.loose);
    WAITS(id, SBX_WAITS_YOU, now_s(s), "");
    OK(id, "fph"); /* "present heading": that is an instruction */
    GOES(id);
    sbx_sim_free(s);
}

/* A departure that ends with vectors goes on by itself after three minutes, when its route goes on. */
static void departure_vectors(void)
{
    sbx_sim *s = fly_world();
    ac *c = in_the_air(s, "LUMIX", 290, 20, 15000, 110);
    fdraft d;
    fleg *l;
    uint32_t id = c->pub.id, t;
    T_CASE("a departure that waits for vectors, and nothing comes behind them");
    fdraft_init(&d, NULL);
    l = fly_leg(&d, SBX_PT_TF, "LUMIX", fly_pt(s, "LUMIX").pos);
    l->sec = FSEC_SID;
    snprintf(l->via, sizeof l->via, "%s", "LUMI1A");
    l = fly_course(&d, SBX_PT_FM, "LUMIX", fly_pt(s, "LUMIX").pos, 90);
    l->sec = FSEC_SID;
    snprintf(l->via, sizeof l->via, "%s", "LUMI1A");
    fly_plan(s, c, &d);
    snprintf(c->plan->sid, sizeof c->plan->sid, "%s", "LUMI1A");
    for (; s->st.ms < 900000u && (sim_get(s, id)->fms.told & FTOLD_WAITS) == 0;)
        play_step(s);
    T_ASSERT((sim_get(s, id)->fms.told & FTOLD_WAITS) != 0);
    t = now_s(s);
    play_run(s, 60);
    GOES(id);
    T_ASSERT(until_waits(s, id, SBX_WAITS_YOU, 300));
    T_ASSERT(now_s(s) - t > 170 && now_s(s) - t < 190);
    sbx_sim_free(s);
}

/* A session that is saved keeps since when; one saved by an older server begins when it is loaded. */
static void saved(void)
{
    sbx_sim *s = play_start(36), *o = play_start(37);
    uint32_t id = play_add(s, "v s p @GA1 C172"), t;
    char err[200];
    buf b;
    T_CASE("saved and loaded");
    OK(id, "taxi g1 m f b b7 28l");
    UNTIL(id, SBX_ST_HOLD_SHORT, 900);
    t = now_s(s);
    play_run(s, 77);
    buf_init(&b, 4u << 20);
    T_EQ_INT(sbx_sim_save(s, &b), 0);
    T_EQ_INT(sbx_sim_load(o, buf_slice(&b), err, sizeof err), 0);
    T_EQ_INT(sbx_sim_at(o, 0)->waits, SBX_WAITS_YOU);
    T_EQ_INT((long long)sbx_sim_at(o, 0)->waits_s, t);
    {
        char *at = strstr(b.p, " idle="), *to = at != NULL ? strstr(at, " idle.since=") : NULL;
        T_ASSERT(at != NULL && to != NULL);
        if (at != NULL && to != NULL) {
            memset(at, ' ', 7);
            memcpy(to, " older.name=", 12); /* as if it were not there: names it does not know are left out */
            T_EQ_INT(sbx_sim_load(o, buf_slice(&b), err, sizeof err), 0);
            T_EQ_INT(sbx_sim_at(o, 0)->waits, SBX_WAITS_YOU);
            T_EQ_INT((long long)sbx_sim_at(o, 0)->waits_s, o->st.ms / 1000u);
        }
    }
    buf_free(&b);
    sbx_sim_free(s);
    sbx_sim_free(o);
}

void suite_sbx_waits(void);
void suite_sbx_waits(void)
{
    on_the_ground();
    at_the_runway();
    short_of_the_other();
    behind_others();
    nose_to_nose();
    in_the_plan();
    after_going_around();
    past_the_plan();
    departure_vectors();
    saved();
    T_CASE("the checks after every step");
    if (play_check.bad)
        printf("%s\n", play_check.first);
    T_EQ_INT(play_check.bad, 0);
}
