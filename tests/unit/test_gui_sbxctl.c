/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab without a window (gui/sbxctl.h): the list, the command
 * line. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/slice.h"
#include "crypto_util.h"
#include "gui/sbxctl.h"
#include "gui/sbxroute.h"
#include "sweatbox/native.h"
#include "sweatbox/sim.h"
#include "sweatbox/types.h"
#include "nav_world.h"
#include "text/gui.h"
#include "harness.h"
#include "suites.h"

static void ac(v2_sbx_aircraft *a, uint64_t id, const char *cs, int st)
{
    memset(a, 0, sizeof *a);
    a->session = id;
    memcpy(a->callsign, cs, strlen(cs));
    memcpy(a->type, "A320", 5);
    a->rules = 'I';
    a->st = (uint8_t)st;
    a->squawk = 2201;
    a->on_ground = st < SBX_ST_DEPARTING || st >= SBX_ST_LANDING;
}

static void order(const sct_list *l, char *out, size_t cap)
{
    size_t i, n = 0;
    for (i = 0; i < l->n && n + 3u < cap; i++) {
        out[n++] = l->row[i].ac.callsign[0];
        if (l->row[i].gone)
            out[n++] = '-';
        if (l->row[i].out)
            out[n++] = '?';
    }
    out[n] = '\0';
}

static void test_list(void)
{
    v2_sbx_aircraft a[5];
    sct_list l;
    char z[32];
    memset(&l, 0, sizeof l);
    ac(&a[0], 1, "CCC", SBX_ST_TAXI);
    ac(&a[1], 2, "AAA", SBX_ST_HOLD_SHORT);
    ac(&a[2], 3, "BBB", SBX_ST_FLYING);
    a[2].alt_ft = 3000;
    T_EQ_INT(sct_list_update(&l, a, 3, 0), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "ABC");
    /* held: a new one at the end, one that went stays in its place */
    ac(&a[1], 4, "ABA", SBX_ST_PARKED);
    T_EQ_INT(sct_list_update(&l, a, 3, 1), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "A-BCA");
    T_EQ_INT(sct_list_find(&l, 4), 3);
    T_EQ_INT(sct_list_update(&l, a, 3, 0), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "ABC");
    /* another order is what was asked for: at once */
    l.by = SCT_BY_ALT;
    l.down = 1;
    T_EQ_INT(sct_list_update(&l, a, 3, 1), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "BAC");
    memcpy(l.filter, "ground", 7);
    T_EQ_INT(sct_list_update(&l, a, 3, 1), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "AC");
    a[0].on_ground = 0; /* took off while the mouse is on the list */
    T_EQ_INT(sct_list_update(&l, a, 3, 1), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "AC?");
    T_EQ_INT(sct_list_update(&l, a, 3, 0), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "A");
    sct_list_free(&l);
    ac(&a[0], 1, "EIN12A", SBX_ST_HOLD_SHORT);
    T_ASSERT(sct_match(&a[0], ""));
    T_ASSERT(sct_match(&a[0], "wait ein"));
    T_ASSERT(sct_match(&a[0], "220 A32"));
    T_ASSERT(!sct_match(&a[0], "ein vfr"));
    T_EQ_INT(sct_waits(&a[0]), 2);
    a[0].cleared_takeoff = 1;
    T_EQ_INT(sct_waits(&a[0]), 0);
}

/* Who waits is the server's word; of an older one, that says nothing of it, a guess by what they do. */
static void test_waiting(void)
{
    v2_sbx_aircraft a;
    ac(&a, 1, "EIN12A", SBX_ST_HOLD_SHORT);
    T_EQ_INT(sct_waits(&a), 2);
    T_EQ_INT(sct_waited(&a, 100), -1); /* since when, it does not say */
    a.waits = V2_SBX_WAITS_NO;
    a.waits_s = -1; /* it says no, whatever that looks like */
    T_EQ_INT(sct_waits(&a), 0);
    T_EQ_INT(sct_waited(&a, 100), -1);
    ac(&a, 1, "EIN12A", SBX_ST_FINAL); /* an older server does not say who is cleared to land: nobody waits for that, or all of them always would */
    T_EQ_INT(sct_waits(&a), 0);
    a.waits = V2_SBX_WAITS_YOU; /* one that knows of it says it in the same words */
    a.waits_s = 60;
    T_EQ_INT(sct_group(&a), SCT_WAITING);
    a.cleared_land = 1;
    a.waits = V2_SBX_WAITS_NO;
    a.waits_s = -1;
    T_EQ_INT(sct_group(&a), SCT_MOVING);
    ac(&a, 1, "EIN12A", SBX_ST_FLYING); /* no guess would have found it */
    T_EQ_INT(sct_waits(&a), 0);
    a.waits = V2_SBX_WAITS_YOU;
    a.waits_s = 60;
    T_EQ_INT(sct_waits(&a), 2);
    T_EQ_INT(sct_waited(&a, 100), 40);
    T_EQ_INT(sct_waited(&a, 59), 0); /* the session's clock came a moment before */
    a.waits_s = 0; /* from the first second on */
    T_EQ_INT(sct_waited(&a, 100), 100);
    a.waits = V2_SBX_WAITS_BEHIND;
    T_EQ_INT(sct_waits(&a), 1);
    T_EQ_INT(sct_group(&a), SCT_MOVING);
    a.waits = V2_SBX_WAITS_HELD;
    T_EQ_INT(sct_waits(&a), 3);
    T_EQ_INT(sct_group(&a), SCT_MOVING);
    a.waits = V2_SBX_WAITS_YOU;
    T_EQ_INT(sct_group(&a), SCT_WAITING);
    ac(&a, 1, "EIN12A", SBX_ST_PARKED);
    T_EQ_INT(sct_group(&a), SCT_PARKED);
}

/* By what they do: those that wait, the longest first; those that move; those parked. */
static void test_situation(void)
{
    v2_sbx_aircraft a[6];
    sct_list l;
    char z[32];
    size_t i;
    memset(&l, 0, sizeof l);
    l.by = SCT_BY_SITUATION;
    ac(&a[0], 1, "AAA", SBX_ST_PARKED);
    ac(&a[1], 2, "BBB", SBX_ST_TAXI);
    ac(&a[2], 3, "CCC", SBX_ST_HOLD_SHORT);
    ac(&a[3], 4, "DDD", SBX_ST_FINAL);
    ac(&a[4], 5, "EEE", SBX_ST_CLEAR);
    for (i = 0; i < 6; i++)
        a[i].waits_s = -1;
    a[2].waits = a[4].waits = V2_SBX_WAITS_YOU;
    a[2].waits_s = 50;
    a[4].waits_s = 20;
    T_EQ_INT(sct_list_update(&l, a, 5, 0), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "ECBDA");
    T_ASSERT(l.row[1].group == SCT_WAITING && l.row[2].group == SCT_MOVING && l.row[3].group == SCT_MOVING && l.row[4].group == SCT_PARKED);
    /* under the mouse nothing moves: neither those that begin to wait, nor those that go on, nor new ones */
    a[1].waits = V2_SBX_WAITS_YOU;
    a[1].waits_s = 10;
    a[4].waits = V2_SBX_WAITS_NO;
    a[4].waits_s = -1;
    ac(&a[5], 6, "FFF", SBX_ST_HOLD_SHORT);
    a[5].waits = V2_SBX_WAITS_YOU;
    a[5].waits_s = 5;
    T_EQ_INT(sct_list_update(&l, a, 6, 1), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "ECBDAF");
    T_ASSERT(l.row[0].group == SCT_WAITING && l.row[2].group == SCT_MOVING && l.row[5].group == SCT_NEW);
    T_EQ_INT(sct_waits(&l.row[2].ac), 2); /* though it says so at once */
    T_EQ_INT(sct_list_update(&l, a, 6, 0), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "FBCDEA");
    T_EQ_INT(l.row[0].group, SCT_WAITING);
    sct_list_free(&l);
}

static int offers(const sct_hint *h, const char *text)
{
    size_t i;
    for (i = 0; i < h->n; i++)
        if (strcmp(h->v[i].text, text) == 0)
            return 1;
    return 0;
}

static void hint_at(const char *line, const sct_names *x, sct_hint *h) { sct_complete(line, strlen(line), x, h); }

static int next_is(const sct_hint *h, const char *part)
{
    return h->cmd != NULL && h->p1 - h->p0 == strlen(part) && memcmp(h->cmd->params + h->p0, part, h->p1 - h->p0) == 0;
}

static void test_complete(void)
{
    sbx_apt a;
    sbxc_view v;
    v2_sbx_aircraft one[2];
    v2_sbx_file file[2];
    sct_names x = {0};
    sct_hint h;
    char line[64];
    sbx_apt_init(&a);
    T_ASSERT(sbx_apt_add(&a, SBX_RUNWAY, "10L", "28R") != NULL);
    T_ASSERT(sbx_apt_add(&a, SBX_TAXIWAY, "K", "") != NULL);
    T_ASSERT(sbx_apt_add(&a, SBX_TAXIWAY, "K", "") != NULL);
    T_ASSERT(sbx_apt_add(&a, SBX_PARKING, "101", "") != NULL);
    memset(&v, 0, sizeof v);
    ac(&one[0], 1, "EIN12A", SBX_ST_PARKED);
    memcpy(one[0].on, "101", 4);
    ac(&one[1], 2, "RYR4CX", SBX_ST_PARKED);
    v.ac = one;
    v.nac = 2;
    memset(file, 0, sizeof file);
    file[0].kind = V2_SBX_F_SCENARIO;
    memcpy(file[0].name, "busy evening", 13);
    file[1].kind = V2_SBX_F_AIRPORT;
    memcpy(file[1].name, "EIZZ", 5);
    v.files = file;
    v.nfiles = 2;
    x.apt = &a;
    x.v = &v;
    x.mine = "";
    x.nav = NULL;
    hint_at("", &x, &h);
    T_ASSERT(h.n == SCT_OFFERS && h.more > 50);
    hint_at("ta", &x, &h); /* and taxispeed */
    T_EQ_INT(h.n, 2);
    T_EQ_STR(h.v[0].text, "taxi ");
    memcpy(line, "ta", 3);
    T_EQ_INT(sct_take(line, sizeof line, &h, 0), 5);
    T_EQ_STR(line, "taxi ");
    hint_at("cto", &x, &h); /* what is there exactly is first */
    T_EQ_STR(h.v[0].text, "cto ");
    T_ASSERT(offers(&h, "ctomlt"));
    hint_at("sto", &x, &h); /* another name for it */
    T_ASSERT(offers(&h, "stop "));
    hint_at("wat", &x, &h); /* sent by programs only */
    T_EQ_INT(h.n, 0);
    hint_at("ei", &x, &h);
    T_ASSERT(offers(&h, "EIN12A, "));
    hint_at("ein12a, po", &x, &h);
    T_EQ_STR(h.v[0].text, "pos");
    T_EQ_INT(h.from, 8);
    hint_at("taxi ", &x, &h);
    T_ASSERT(next_is(&h, "PATH"));
    T_ASSERT(offers(&h, "k ") && offers(&h, "28r ") && offers(&h, "hs "));
    T_EQ_INT(h.n, 4); /* k once, though it has two parts */
    hint_at("taxi k 28r hs ", &x, &h);
    T_ASSERT(next_is(&h, "POINTS"));
    hint_at("taxi k @1", &x, &h);
    T_ASSERT(offers(&h, "@101 "));
    T_EQ_STR(h.v[0].note, T(gui_sweatbox_offer_stand_taken));
    hint_at("p; in 30 cr", &x, &h);
    T_EQ_STR(h.v[0].text, "cross ");
    hint_at("spacing o", &x, &h);
    T_ASSERT(offers(&h, "on ") && offers(&h, "off "));
    hint_at("scenario busy e", &x, &h);
    T_EQ_INT(h.n, 1);
    memcpy(line, "scenario busy e", 16);
    T_ASSERT(sct_take(line, sizeof line, &h, 0) > 0);
    T_EQ_STR(line, "scenario busy evening");
    hint_at("rm airport ", &x, &h);
    T_EQ_INT(h.n, 1);
    T_EQ_STR(h.v[0].text, "EIZZ");
    hint_at("nosuch 1", &x, &h);
    T_ASSERT(h.unknown && h.cmd == NULL);
    /* what it holds short of */
    hint_at("hs ", &x, &h);
    T_ASSERT(next_is(&h, "POINTS") && offers(&h, "k ") && offers(&h, "28r "));
    hint_at("hold short ", &x, &h);
    T_ASSERT(offers(&h, "k ") && offers(&h, "28r "));
    /* who goes first: another aircraft, and then a way */
    x.mine = "RYR4CX";
    hint_at("giveway ", &x, &h);
    T_ASSERT(next_is(&h, "CALLSIGN"));
    T_ASSERT(offers(&h, "EIN12A ") && h.n == 1);
    hint_at("follow ei", &x, &h);
    T_ASSERT(offers(&h, "EIN12A ") && h.n == 1);
    hint_at("behind ein12a ", &x, &h);
    T_ASSERT(offers(&h, "taxi ") && offers(&h, "push ") && h.n == 2);
    hint_at("giveway ein12a taxi k 2", &x, &h);
    T_ASSERT(offers(&h, "28r "));
    x.mine = NULL;
    /* add says where in three ways */
    hint_at("add i l ", &x, &h);
    T_ASSERT(next_is(&h, "p|t|j|h"));
    hint_at("add i l j ", &x, &h);
    T_ASSERT(next_is(&h, "RUNWAY"));
    T_ASSERT(offers(&h, "28r ") && offers(&h, "@"));
    hint_at("add i l j @101 ", &x, &h);
    T_ASSERT(next_is(&h, "TYPE"));
    hint_at("add i l j -120 8 ", &x, &h);
    T_ASSERT(next_is(&h, "ALTITUDE"));
    hint_at("add i l j 28r ", &x, &h);
    T_ASSERT(next_is(&h, "MILES|@STAND|-BEARING"));
    hint_at("add i l j lumix ", &x, &h);
    T_ASSERT(next_is(&h, "ALTITUDE"));
    sbx_apt_free(&a);
}

/* A line that names another aircraft, or is about to. */
static void test_other(void)
{
    static const struct {
        const char *line;
        int what, at, n, way;
        const char *is;
    } L[] = {{"giveway ", SCT_GIVES_WAY, 8, 0, 0, NULL},
             {"giveway", SCT_GIVES_WAY, 7, 0, 0, NULL},
             {" gw ein12a ", SCT_GIVES_WAY, 4, 6, 0, "EIN12A"},
             {"YIELD EIN12A,", SCT_GIVES_WAY, 6, 6, 0, "EIN12A"},
             {"behind 4cx", SCT_GIVES_WAY, 7, 3, 0, "RYR4CX"},   /* its end */
             {"follow yr4", SCT_FOLLOWS, 7, 3, 0, "RYR4CX"},     /* or a part of it, if that is enough */
             {"follow 12", SCT_FOLLOWS, 7, 2, 0, "EIN12A"},      /* the end of none, in one */
             {"follow 2a", SCT_FOLLOWS, 7, 2, 0, NULL},          /* two of them end so */
             {"follow a", SCT_FOLLOWS, 7, 1, 0, NULL},           /* one letter is too little */
             {"follow baw1", SCT_FOLLOWS, 7, 4, 0, NULL},
             {"giveway ein12a taxi k 28r", SCT_GIVES_WAY, 8, 6, 15, "EIN12A"},
             {"follow 4cx, push", SCT_FOLLOWS, 7, 3, 12, "RYR4CX"},
             {"giveway ein12a taxiing", SCT_NO_OTHER, 0, 0, 0, NULL},
             {"giveway ein12a hold", SCT_NO_OTHER, 0, 0, 0, NULL},
             {"giveway ein12a; hold", SCT_NO_OTHER, 0, 0, 0, NULL},
             {"visual 28l behind ", SCT_BEHIND, 18, 0, 0, NULL},
             {"cva 28l behind ein12a", SCT_BEHIND, 15, 6, 0, "EIN12A"},
             {"visual behind ein12a", SCT_BEHIND, 14, 6, 0, "EIN12A"},
             {"visual 28l behind 4cx", SCT_BEHIND, 18, 3, 0, NULL}, /* it takes only all of it */
             {"visual 28l behind ein12a x", SCT_NO_OTHER, 0, 0, 0, NULL},
             {"visual 28l beh", SCT_NO_OTHER, 0, 0, 0, NULL},
             {"visual 28l", SCT_NO_OTHER, 0, 0, 0, NULL},
             {"taxi k 28r", SCT_NO_OTHER, 0, 0, 0, NULL},
             {"behin", SCT_NO_OTHER, 0, 0, 0, NULL},
             {"", SCT_NO_OTHER, 0, 0, 0, NULL}};
    sbxc_view v;
    v2_sbx_aircraft one[3];
    size_t i;
    memset(&v, 0, sizeof v);
    ac(&one[0], 1, "EIN12A", SBX_ST_TAXI);
    ac(&one[1], 2, "RYR4CX", SBX_ST_TAXI);
    ac(&one[2], 3, "DLH92A", SBX_ST_TAXI);
    v.ac = one;
    v.nac = 3;
    for (i = 0; i < sizeof L / sizeof L[0]; i++) {
        const v2_sbx_aircraft *a;
        sct_other o;
        sct_names_other(L[i].line, &o);
        a = sct_other_of(&v, L[i].line, &o);
        if (o.what != L[i].what || (int)o.at != L[i].at || (int)o.n != L[i].n || (int)o.way != L[i].way ||
            (a == NULL) != (L[i].is == NULL) || (a != NULL && strcmp(a->callsign, L[i].is) != 0))
            printf("\"%s\": %d, %d + %d, way %d, %s\n", L[i].line, o.what, (int)o.at, (int)o.n, (int)o.way, a != NULL ? a->callsign : "none");
        T_EQ_INT(o.what, L[i].what);
        T_EQ_INT(o.at, L[i].at);
        T_EQ_INT(o.n, L[i].n);
        T_EQ_INT(o.way, L[i].way);
        T_EQ_INT(sct_way_at(L[i].line), L[i].way);
        T_ASSERT(a == NULL ? L[i].is == NULL : L[i].is != NULL && strcmp(a->callsign, L[i].is) == 0);
    }
}

/* Names of the navigation data, where the table has a place for them. */
static void test_complete_nav(void)
{
    static const struct {
        const char *line, *offer;
    } T[] = {{"dct lum", "lumix "},          {"dct ", "xdb "},                {"rte lumi", "lumi2r "},      {"rte x", "x7 "},
             {"then ku", "kugan "},          {"then x7 ba", "banor "},        {"then af", "after "},        {"then after ku", "kugan "},
             {"via x", "x7 "},               {"via x7 ba", "banor "},         {"sid ", "lumi1a "},          {"sid lumi1a", "lumi1a.lumix "},
             {"sid LUMI1A.t", "lumi1a.tevka "}, {"star lumi2r.", "lumi2r.lumix "}, {"star lumi2r 2", "28l "},  {"app il", "ils28l "},
             {"app rnav", "rnavz28l "},      {"app 28", "28l "},              {"app 28l ge", "gerpa "},     {"app 28l v", "vectors "},
             {"chart lumi", "lumi1a "},      {"add i l j lu", "lumi2r "},     {"add i l j lu", "lumix "},   {"arrivals ro", "rosd1n "},
             {"at ku", "kugan "},            {"at kugan c", "cm "},           {"at kugan cfix lu", "lumix "}, {"at 5nm from kugan f", "fh "},
             {"at 5000 f", "fh "},            {"in 30 at kugan dct lu", "lumix "}, {"spd 180 until ku", "kugan "}, {"visual 28l b", "behind "},
             {"visual 28l behind ei", "EIN12A "}, {"hfix kugan p", "published "}, {"fp b738 90 lumi1", "lumi1a "}, {"cm 5000 ", "by "},
             {"add rte ku", "kugan "},       {"add lumix 9000 rte x", "x7 "}, {"arrivals 4 8 rte lumi", "lumi2r "}};
    sbx_apt a;
    v2_sbx_aircraft ac, two[2];
    sbxc_view v;
    sct_names x = {0};
    sct_hint h;
    size_t i;
    const sbx_nav *world;
    T_EQ_INT(nav_world_apt(&a), 0);
    memset(&ac, 0, sizeof ac);
    memcpy(ac.callsign, "EIN12A", 7);
    memset(&v, 0, sizeof v);
    v.ac = &ac;
    v.nac = 1;
    memset(&x, 0, sizeof x);
    x.apt = &a;
    x.v = &v;
    x.mine = "";
    x.nav = world = nav_world();
    T_ASSERT(x.nav != NULL);
    for (i = 0; x.nav != NULL && i < sizeof T / sizeof T[0]; i++) {
        hint_at(T[i].line, &x, &h);
        t_checks++;
        if (!offers(&h, T[i].offer))
            t_fail(__FILE__, __LINE__, "\"%s\" does not offer \"%s\" but \"%s\" and %u more", T[i].line, T[i].offer, h.n > 0 ? h.v[0].text : "",
                   (unsigned)(h.n + h.more));
    }
    hint_at("dct lum", &x, &h);
    T_EQ_INT(strcmp(h.v[0].note, "") != 0, 1);
    memset(two, 0, sizeof two); /* nobody is offered to follow itself: neither the one selected nor the one that the line is for */
    memcpy(two[0].callsign, "EIN12A", 7);
    memcpy(two[1].callsign, "EIN45P", 7);
    v.ac = two;
    v.nac = 2;
    x.mine = "EIN12A";
    hint_at("visual 28l behind ", &x, &h);
    T_ASSERT(offers(&h, "EIN45P ") && !offers(&h, "EIN12A "));
    hint_at("EIN45P, visual 28l behind ei", &x, &h);
    T_ASSERT(offers(&h, "EIN12A ") && !offers(&h, "EIN45P "));
    hint_at("ei", &x, &h); /* whom a line is for can be anybody */
    T_ASSERT(offers(&h, "EIN12A, ") && offers(&h, "EIN45P, "));
    x.apt = NULL; /* before the airport is there */
    hint_at("star lumi2r.", &x, &h);
    T_ASSERT(offers(&h, "lumi2r.lumix "));
    x.nav = NULL; /* the session has none, or it is private */
    hint_at("dct lum", &x, &h);
    T_EQ_INT(h.n, 0);
    sbx_nav_drop(world);
    sbx_apt_free(&a);
}

/* `exit` offers the taxiways that meet the runway the aircraft lands on. */
static void test_exits(void)
{
    static const struct {
        const char *name;
        double at[2][2];
    } WAY[] = {{"E1", {{53.4200, -6.2500}, {53.4220, -6.2490}}},   /* from 28's centre line */
              {"E2", {{53.4180, -6.2400}, {53.4220, -6.2400}}},   /* across it */
              {"F", {{53.4230, -6.2600}, {53.4230, -6.2300}}},    /* beside it */
              {"G", {{53.4300, -6.2800}, {53.4310, -6.2700}}}};   /* from the other runway */
    static const sbx_pt R1[] = {{53.4200, -6.2700}, {53.4200, -6.2300}}, R2[] = {{53.4100, -6.2800}, {53.4400, -6.2800}};
    sbx_apt a;
    sbxc_view v;
    v2_sbx_aircraft one;
    sct_names x = {0};
    sct_hint h;
    sbx_surface *s;
    size_t i;
    sbx_apt_init(&a);
    T_ASSERT((s = sbx_apt_add(&a, SBX_RUNWAY, "10", "28")) != NULL && sbx_surface_insert(s, 0, R1[0]) == 0 && sbx_surface_insert(s, 1, R1[1]) == 0);
    T_ASSERT((s = sbx_apt_add(&a, SBX_RUNWAY, "18", "36")) != NULL && sbx_surface_insert(s, 0, R2[0]) == 0 && sbx_surface_insert(s, 1, R2[1]) == 0);
    for (i = 0; i < sizeof WAY / sizeof WAY[0]; i++) {
        sbx_pt p, q;
        p.lat = WAY[i].at[0][0];
        p.lon = WAY[i].at[0][1];
        q.lat = WAY[i].at[1][0];
        q.lon = WAY[i].at[1][1];
        s = sbx_apt_add(&a, SBX_TAXIWAY, WAY[i].name, "");
        T_ASSERT(s != NULL && sbx_surface_insert(s, 0, p) == 0 && sbx_surface_insert(s, 1, q) == 0);
    }
    memset(&v, 0, sizeof v);
    ac(&one, 1, "EIN12A", SBX_ST_FINAL);
    memcpy(one.runway, "28", 3);
    v.ac = &one;
    v.nac = 1;
    x.apt = &a;
    x.v = &v;
    x.mine = "EIN12A";
    hint_at("exit ", &x, &h);
    T_ASSERT(next_is(&h, "TAXIWAY"));
    T_EQ_INT(h.n, 2);
    T_ASSERT(offers(&h, "e1 ") && offers(&h, "e2 "));
    hint_at("vacate e2 ", &x, &h);
    T_ASSERT(offers(&h, "l ") && offers(&h, "r "));
    memcpy(one.runway, "18", 3);
    hint_at("exit ", &x, &h);
    T_EQ_INT(h.n, 1);
    T_ASSERT(offers(&h, "g "));
    x.mine = ""; /* for nobody yet: those of all runways */
    hint_at("exit ", &x, &h);
    T_EQ_INT(h.n, 3);
    hint_at("push ", &x, &h); /* and here it can be any */
    T_ASSERT(offers(&h, "f "));
    sbx_apt_free(&a);
}

static int apt_read(sbx_apt *a);

/* `push`: taxiways, then "facing" and a direction, then "pull forward" and a place. */
static void test_push_words(void)
{
    sbx_apt a;
    sbxc_view v;
    v2_sbx_aircraft one;
    sct_names x = {0};
    sct_hint h;
    if (apt_read(&a) != 0) {
        T_ASSERT(0);
        return;
    }
    memset(&v, 0, sizeof v);
    ac(&one, 1, "EIN12A", SBX_ST_PARKED);
    v.ac = &one;
    v.nac = 1;
    x.apt = &a;
    x.v = &v;
    x.mine = "EIN12A";
    hint_at("push ", &x, &h);
    T_ASSERT(offers(&h, "facing ") && offers(&h, "pull forward ") && !offers(&h, "hs "));
    hint_at("push f", &x, &h);
    T_ASSERT(offers(&h, "f1 ") && offers(&h, "facing ") && !offers(&h, "28l "));
    hint_at("push f1 e", &x, &h); /* and on, over the next one */
    T_ASSERT(offers(&h, "e1 "));
    hint_at("push f1 facing ", &x, &h);
    T_ASSERT(offers(&h, "east ") && offers(&h, "northwest ") && !offers(&h, "f1 "));
    hint_at("push f1 facing nor", &x, &h);
    T_EQ_INT(h.n, 3);
    hint_at("push f1 facing east pull forward ", &x, &h);
    T_ASSERT(offers(&h, "abeam ") && offers(&h, "f1 ") && !offers(&h, "east "));
    hint_at("push f1 facing east pull forward @40", &x, &h);
    T_ASSERT(offers(&h, "@401r ") && !offers(&h, "f1 "));
    hint_at("taxi ", &x, &h);
    T_ASSERT(h.n > 0 && !offers(&h, "facing ") && !offers(&h, "pull forward "));
    sbx_apt_free(&a);
}

static void test_split(void)
{
    const char *at = "ein12a, taxi k 28r; cto; ;RYR4CX, hold; p";
    char to[16] = "", cmd[128], err[400], want[400];
    T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), 1);
    T_EQ_STR(to, "EIN12A");
    T_EQ_STR(cmd, "taxi k 28r");
    T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), 1);
    T_EQ_STR(to, "EIN12A");
    T_EQ_STR(cmd, "cto");
    T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), 1);
    T_EQ_STR(to, "RYR4CX");
    T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), 1);
    T_EQ_STR(cmd, "p");
    T_ASSERT(!sct_for_aircraft(cmd));
    T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), 0);
    { /* one that does not fit is not left out without a word */
        static char big[V2_SBX_LINE_MAX + 40];
        memset(big, 'x', sizeof big - 1u);
        memcpy(big, "p; remarks ", 11);
        at = big;
        T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), 1);
        T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), -1);
        T_EQ_STR(err, T(gui_sweatbox_line_too_long));
        at = " ;; p";
        T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), 1);
    }
    to[0] = '\0';
    at = "in 30 cto";
    T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), -1);
    (void)text_snprintf(want, sizeof want, T(gui_sweatbox_line_for_aircraft), 2, "in");
    T_EQ_STR(err, want);
    T_ASSERT(sct_for_aircraft("at dub fh 120") && sct_for_aircraft("in 30 at 5000 fh 120"));
    T_ASSERT(sct_for_aircraft("in 30 cto") && !sct_for_aircraft("in 30 p") && !sct_for_aircraft("nosuch"));
}

/* Any line at any cursor: nothing is read outside it, and what is offered can be taken. */
static void test_any(void)
{
    static const char *const bits[] = {"taxi", " ", ";", ",", "in", "30", "add", "@", "-", "EIN12A", "hs", "say", "k", "rm", "\t", "airport",
                                       "at", "app", "then", "cfix", "from", "xdb", "28l", "star", "lumi2r", "."};
    uint32_t rnd = 7;
    sct_names x = {0};
    sct_hint h;
    int i, k, bad = 0;
    memset(&x, 0, sizeof x);
    x.mine = "";
    x.nav = nav_world();
    for (i = 0; i < 20000; i++) {
        char z[128], t[256];
        size_t n = 0;
        z[0] = '\0';
        for (k = 0; k < 9; k++) {
            const char *b;
            rnd = rnd * 1664525u + 1013904223u;
            b = bits[(rnd >> 20) % (sizeof bits / sizeof bits[0])];
            memcpy(z + n, b, strlen(b) + 1u);
            n += strlen(b);
        }
        sct_complete(z, (rnd >> 8) % (n + 1u), &x, &h);
        bad += h.from > h.to || h.to > n;
        memcpy(t, z, n + 1u);
        if (h.n > 0)
            bad += sct_take(t, sizeof t, &h, h.n - 1u) == 0;
    }
    sbx_nav_drop(x.nav);
    T_EQ_INT(bad, 0);
}

static void test_title(void)
{
    char z[200], what[160], want[200];
    T_CASE("a window's title");
    sct_title(z, sizeof z, "", 0, "");
    T_EQ_STR(z, T(gui_sweatbox_title));
    sct_title(z, sizeof z, "", 1, "Dublin"); /* nothing is open: nothing to save */
    text_snprintf(want, sizeof want, T(gui_sweatbox_title_network), "Dublin");
    T_EQ_STR(z, want);
    sct_session_title(what, sizeof what, "Morning", "EIDW");
    text_snprintf(want, sizeof want, T(gui_sweatbox_title_session), "Morning", "EIDW");
    T_EQ_STR(what, want);
    sct_title(z, sizeof z, what, 0, "Dublin");
    text_snprintf(want, sizeof want, T(gui_sweatbox_title_of_network), what, "Dublin");
    T_EQ_STR(z, want);
    sct_session_title(what, sizeof what, "Morning", ""); /* no airport yet */
    T_EQ_STR(what, "Morning");
    sct_session_title(what, sizeof what, "", "EIDW");
    T_EQ_STR(what, "EIDW");
    sct_title(z, sizeof z, "EIDW.airport.json", 0, "");
    text_snprintf(want, sizeof want, T(gui_sweatbox_title_of), "EIDW.airport.json");
    T_EQ_STR(z, want);
    sct_title(z, sizeof z, "EIDW.airport.json", 1, "");
    text_snprintf(want, sizeof want, T(gui_sweatbox_title_of), "* EIDW.airport.json");
    T_EQ_STR(z, want);
}

/* Which end of a runway is meant by a place on it. */
static void test_ends(void)
{
    sbx_apt a;
    const sbx_surface *rw, *other;
    const char *z;
    double course, len;
    int i, k;
    T_CASE("the end of a runway that is meant");
    T_ASSERT(nav_world_apt(&a) == 0);
    i = sbx_apt_find(&a, SBX_RUNWAY, "10L", NULL);
    k = sbx_apt_find(&a, SBX_RUNWAY, "16", NULL);
    T_ASSERT(i >= 0 && k >= 0);
    rw = &a.s[i];
    other = &a.s[k];
    course = sbx_bearing(rw->pt[0], rw->pt[1]);
    len = sbx_dist_nm(rw->pt[0], rw->pt[1]);
    T_ASSERT(sct_in_use("28R 28L 34", "28R") && sct_in_use("28R 28L 34", "34") && sct_in_use("28R", "28R"));
    T_ASSERT(!sct_in_use("28R 28L 34", "28") && !sct_in_use("28R 28L 34", "4") && !sct_in_use("28R 28L 34", "10L"));
    T_ASSERT(!sct_in_use("", "28R") && !sct_in_use(NULL, "28R") && !sct_in_use("28R 28L 34", ""));
    z = sct_end_in_use("28R 28L 34", rw);
    T_ASSERT(z != NULL && strcmp(z, "28R") == 0);
    z = sct_end_in_use("10L 10R 16", other);
    T_ASSERT(z != NULL && strcmp(z, "16") == 0);
    T_ASSERT(sct_end_in_use("28L", rw) == NULL && sct_end_in_use(NULL, rw) == NULL); /* an older server */
    for (k = 0; k <= 100; k += 5) {
        const sbx_pt p = sbx_offset(rw->pt[0], course, len * (k == 0 ? 0.001 : k == 100 ? 0.999 : k / 100.0));
        if (k != 15) /* the border */
            T_EQ_INT(sct_end_meant("28R 28L 34", rw, p), k > 15);
        if (k != 85)
            T_EQ_INT(sct_end_meant("10L 10R 16", rw, p), k > 85);
        if (k != 50) /* nobody knows which is in use: the nearer one */
            T_EQ_INT(sct_end_meant("", rw, p), k > 50);
        T_EQ_INT(sct_runway_at(&a, p), i);
        T_EQ_INT(sct_runway_at(&a, sbx_offset(p, course + 90.0, 70.0 / 6076.12)), i); /* its edge: 75 ft */
        T_EQ_INT(sct_runway_at(&a, sbx_offset(p, course - 90.0, 85.0 / 6076.12)), -1);
    }
    T_EQ_INT(sct_runway_at(&a, sbx_offset(rw->pt[0], course, -0.01)), -1);
    T_EQ_INT(sct_runway_at(&a, sbx_offset(rw->pt[1], course, 0.01)), -1);
    sbx_apt_free(&a);
}

void suite_gui_sbxctl(void)
{
    test_ends();
    test_title();
    T_CASE("sbxctl: list");
    test_list();
    test_waiting();
    test_situation();
    T_CASE("sbxctl: actions");
    T_CASE("sbxctl: completion");
    test_complete();
    test_other();
    test_exits();
    test_push_words();
    test_complete_nav();
    T_CASE("sbxctl: lines");
    test_split();
    T_CASE("sbxctl: any line");
    test_any();
}

/* ---- taxi routes by clicking (gui/sbxroute.h) --------------------------------------------- */

static sbx_pt grid(double e, double n) /* feet from a place at Dublin */
{
    sbx_pt p;
    p.lat = 53.42 + n / 364567.0;
    p.lon = -6.27 + e / 217800.0;
    return p;
}

static void way(sbx_apt *a, sbx_kind kind, const char *name, const char *name2, const double *xy, size_t n)
{
    sbx_surface *s = sbx_apt_add(a, kind, name, name2);
    size_t i;
    for (i = 0; i < n; i++)
        T_EQ_INT(sbx_surface_insert(s, i, grid(xy[2u * i], xy[2u * i + 1u])), 0);
}

static sbr_place on(int surface, sbx_pt at)
{
    sbr_place p;
    p.surface = surface;
    p.at = at;
    return p;
}

static int click(const sbr *g, sbr_route *r, int surface, sbx_pt at)
{
    sbr_place p = on(surface, at);
    return sbr_click(g, r, &p);
}

/* An A320 on that stand; or on that taxiway, facing hdg. */
static sbr_who jet(sbx_pt from, const char *taxiway, double hdg)
{
    sbr_who w;
    memset(&w, 0, sizeof w);
    w.ac.from = from;
    w.ac.hdg_true = hdg;
    w.ac.type = "A320";
    w.ac.on = taxiway;
    w.ac.parked = taxiway[0] == '\0';
    return w;
}

/* Is the line those words and then a point, no farther than that from at? */
static int to_point(const char *line, const char *words, sbx_pt at, double ft)
{
    size_t n = strlen(words);
    sbx_pt p;
    return strncmp(line, words, n) == 0 && line[n] == ' ' && sbr_is_point(line + n + 1u, strlen(line) - n - 1u, &p) &&
           sbx_dist_ft(p, at) <= ft;
}

/* Three taxiways that meet in one place, as F, B and B4 do at Dublin. */
static void test_route_onto(void)
{
    static const double rw[] = {4200, 500, -4600, 500}, f[] = {0, -2000, 0, 0}, b[] = {-3000, 0, 0, 0, 4000, 0}, b7[] = {4000, 0, 4000, 500},
                        b4[] = {0, 0, -700, 500}, st[] = {200, -1000};
    sbx_apt a;
    sbr *g;
    sbr_route r;
    sbr_who who = jet(grid(200, -1000), "", -1.0);
    sbx_apt_init(&a);
    way(&a, SBX_RUNWAY, "28L", "10R", rw, 2);
    way(&a, SBX_TAXIWAY, "F", "", f, 2);
    way(&a, SBX_TAXIWAY, "B", "", b, 3);
    way(&a, SBX_TAXIWAY, "B7", "", b7, 2);
    way(&a, SBX_TAXIWAY, "B4", "", b4, 2);
    way(&a, SBX_PARKING, "200", "", st, 1);
    (void)sbx_apt_join(&a, -1);
    g = sbr_new(&a);
    T_ASSERT(g != NULL);
    memset(&r, 0, sizeof r);
    sbr_begin(&r, &who, "taxi ");
    T_EQ_INT(click(g, &r, 0, grid(4200, 500)), 0);
    T_EQ_STR(r.line, "taxi f b b7 28l"); /* all of the runway */
    T_EQ_INT(sbr_undo(g, &r), 0);
    T_EQ_STR(r.line, "taxi ");
    T_EQ_INT(click(g, &r, 4, grid(-350, 250)), 0);
    T_ASSERT(to_point(r.line, "taxi f b4", grid(-350, 250), 3.0));
    T_EQ_INT(click(g, &r, 0, grid(4200, 500)), 0);
    T_EQ_STR(r.line, "taxi f b4 28l");   /* onto it there, not onto B4 and back */
    T_EQ_INT(sbr_undo(g, &r), 0);
    T_EQ_INT(click(g, &r, 2, grid(3000, 0)), 0);
    T_ASSERT(to_point(r.line, "taxi f b", grid(3000, 0), 3.0)); /* B4 was not meant: nobody turns round on it */
    T_EQ_INT(sbr_undo(g, &r), 0);
    T_ASSERT(to_point(r.line, "taxi f b4", grid(-350, 250), 3.0));
    T_EQ_INT(sbr_undo(g, &r), 0);
    T_EQ_INT(sbr_undo(g, &r), -1);
    T_EQ_INT(click(g, &r, 3, grid(4000, 498)), 0);
    T_EQ_STR(r.line, "taxi f b b7");     /* to its end: that is what the name alone says */
    T_EQ_INT(r.exact, 1);
    sbr_end(&r);
    sbr_free(g);
    sbx_apt_free(&a);
}

static void test_route(void)
{
    /*   09 ======+=========+====== 27      runway at 1000
     *            C    22   D               A at 0 from west to east, 04/22 across it
     *   A  ------+----x----+------+
     *   stand 7                   B (goes back to the runway's end)           */
    static const double rw[] = {0, 1000, 6000, 1000}, a1[] = {0, 0, 1000, 0, 2500, 0, 4000, 0, 6000, 0}, c1[] = {1000, 0, 1000, 1000},
                        d1[] = {4000, 0, 4000, 1000}, b1[] = {6000, 0, 6000, 1000}, x1[] = {2500, -900, 2500, 900}, st[] = {100, -300},
                        ho[] = {4000, 800};
    sbx_apt a;
    sbr *g;
    sbr_route r;
    sbr_piece pc;
    sbr_place to;
    sbr_who who = jet(grid(100, -300), "", -1.0), out = jet(grid(1000, 700), "C", 180.0);
    sbx_pt line[2];
    char was[SBX_LINE_MAX + 1];
    int i;
    sbx_apt_init(&a);
    way(&a, SBX_RUNWAY, "9", "27", rw, 2);
    way(&a, SBX_TAXIWAY, "A", "", a1, 5);
    way(&a, SBX_TAXIWAY, "C", "", c1, 2);
    way(&a, SBX_TAXIWAY, "D", "", d1, 2);
    way(&a, SBX_TAXIWAY, "B", "", b1, 2);
    way(&a, SBX_RUNWAY, "4", "22", x1, 2);
    way(&a, SBX_PARKING, "7", "", st, 1);
    way(&a, SBX_HOLD, "D1", "", ho, 1);
    (void)sbx_apt_join(&a, -1);
    g = sbr_new(&a);
    T_ASSERT(g != NULL);
    memset(&r, 0, sizeof r);
    sbr_begin(&r, &who, "taxi ");
    T_EQ_INT(click(g, &r, 0, grid(5000, 1000)), 0); /* nearer to 27's end: all of the runway */
    T_EQ_STR(r.line, "taxi a b 27");
    T_EQ_INT(click(g, &r, 0, grid(500, 1000)), 0);  /* there after all */
    T_EQ_STR(r.line, "taxi a c 9");
    T_EQ_INT(click(g, &r, 3, grid(4000, 500)), 0);  /* a taxiway after a runway: that is not where it goes */
    T_ASSERT(to_point(r.line, "taxi a d", grid(4000, 500), 3.0));
    T_EQ_INT(click(g, &r, 0, grid(5000, 1000)), 0);
    T_EQ_STR(r.line, "taxi a d 27");
    T_EQ_INT(sbr_hold(g, &r, "22"), 0);
    T_EQ_STR(r.line, "taxi a d 27 hs 22");
    T_EQ_INT(sbr_hold(g, &r, "04"), 0);                 /* the same runway */
    T_EQ_STR(r.line, "taxi a d 27");
    T_EQ_INT(sbr_undo(g, &r), 0);                       /* the last thing done, whatever it was */
    T_EQ_STR(r.line, "taxi a d 27 hs 22");
    T_EQ_INT(sbr_undo(g, &r), 0);
    T_EQ_STR(r.line, "taxi a d 27");
    for (i = 0; sbr_undo(g, &r) == 0; i++) {}
    T_EQ_INT(i, 4);
    T_EQ_STR(r.line, "taxi ");

    T_CASE("sbxroute: seen before it is clicked");
    T_EQ_INT(click(g, &r, 1, grid(3000, 0)), 0);
    memcpy(was, r.line, sizeof was);
    to = on(3, grid(4000, 500));
    T_EQ_INT(sbr_try(g, &r, &to, &pc), 0);
    T_ASSERT(sbx_dist_ft(pc.pt[pc.from], grid(3000, 0)) < 3.0 && sbx_dist_ft(pc.pt[pc.npt - 1u], grid(4000, 500)) < 3.0); /* the new piece, no more */
    T_ASSERT(fabs(pc.ft - 1500.0) < 10.0 && pc.less_ft == 0.0);
    T_EQ_STR(pc.names, "A D");
    T_EQ_STR(pc.to, "");
    to = on(0, grid(5000, 1000));
    T_EQ_INT(sbr_try(g, &r, &to, &pc), 0);
    T_EQ_STR(pc.to, "27");
    T_EQ_STR(pc.names, "A B");
    to = on(1, grid(2000, 0));
    T_EQ_INT(sbr_try(g, &r, &to, &pc), 0);              /* on what is there already: it gets shorter */
    T_ASSERT(pc.ft == 0.0 && fabs(pc.less_ft - 1000.0) < 10.0 && pc.from + 1u == pc.npt);
    T_EQ_STR(r.line, was);
    T_EQ_INT(sbr_click(g, &r, &to), 0);
    T_ASSERT(to_point(r.line, "taxi a", grid(2000, 0), 3.0));
    T_EQ_INT(sbr_shown(g, &r, &pc), 0);
    T_ASSERT(sbx_dist_ft(pc.pt[pc.npt - 1u], grid(2000, 0)) < 3.0);
    T_EQ_INT(sbr_mark(g, &r, 0, &line[0]), 0);          /* it does not get to the first place any more */
    T_EQ_INT(sbr_mark(g, &r, 1, &line[0]), 1);

    T_CASE("sbxroute: holding points, arrivals, lines written by hand");
    sbr_begin(&r, &who, "taxi ");
    T_EQ_INT(click(g, &r, 7, grid(4000, 800)), 0);      /* its nose is there */
    T_ASSERT(to_point(r.line, "taxi a d", grid(4000, 800.0 - sbx_type_find("A320")->length_ft / 2.0), 3.0));
    sbr_begin(&r, &out, "taxi ");
    T_EQ_INT(click(g, &r, 6, grid(100, -300)), 0);
    T_EQ_STR(r.line, "taxi c a @7");
    sbr_begin(&r, &who, "taxi A hs 04");
    T_EQ_INT(click(g, &r, 0, grid(5900, 1000)), 0);
    T_EQ_STR(r.line, "taxi A b 27 hs 04");
    sbr_begin(&r, &who, "taxi A");
    T_EQ_INT(click(g, &r, 3, grid(4000, 500)), 0);      /* it turns off before the end of A */
    T_ASSERT(to_point(r.line, "taxi A d", grid(4000, 500), 3.0));
    T_EQ_INT(r.exact, 1);
    T_EQ_INT(click(g, &r, 1, grid(2000, 0)), 0);        /* back onto what was written */
    T_ASSERT(to_point(r.line, "taxi A", grid(2000, 0), 3.0));
    sbr_begin(&r, &out, "taxi a 27");
    T_EQ_INT(click(g, &r, 6, grid(100, -300)), 0);
    T_EQ_STR(r.line, "taxi a @7");
    T_EQ_INT(click(g, &r, 99, grid(0, 0)), -1);
    T_EQ_STR(r.line, "taxi a @7");

    T_CASE("sbxroute: points beside the taxiways");
    sbr_begin(&r, &who, "taxi ");
    T_EQ_INT(click(g, &r, SBR_POINT, grid(700, 400)), 0);
    T_ASSERT(sbr_is_point(r.line + 5, strlen(r.line) - 5u, &line[0]));
    T_ASSERT(sbx_dist_ft(line[0], grid(700, 400)) < 3.0);
    T_EQ_INT(click(g, &r, SBR_POINT, grid(900, 600)), 0);
    T_EQ_INT(click(g, &r, 0, grid(500, 1000)), 0); /* C is where the last point is, A was not on the way */
    T_ASSERT(strlen(r.line) > 9 && strcmp(r.line + strlen(r.line) - 4u, " c 9") == 0 && strstr(r.line, " a ") == NULL);
    T_EQ_INT(sbr_undo(g, &r), 0);
    T_EQ_INT(sbr_undo(g, &r), 0);
    T_ASSERT(sbr_is_point(r.line + 5, strlen(r.line) - 5u, &line[1]) && sbx_dist_ft(line[0], line[1]) < 1.0);
    T_EQ_INT(sbr_undo(g, &r), 0);
    T_EQ_STR(r.line, "taxi ");
    for (i = 0; i < 200 && click(g, &r, SBR_POINT, grid(100 + 60 * i, 400)) == 0; i++) {}
    T_ASSERT(i > 10 && i < 100); /* no longer than a command can be */
    T_ASSERT(strlen(r.line) <= SBX_LINE_MAX);
    T_ASSERT(!sbr_is_point("a", 1, &line[0]) && !sbr_is_point("28L", 3, &line[0]) && !sbr_is_point("53.4/", 5, &line[0]) &&
             !sbr_is_point("95.1/-6.2", 9, &line[0]) && sbr_is_point("-53.4/+6.2", 10, &line[0]) == sbr_is_point("-53.4/6.2", 9, &line[0]));

    T_CASE("sbxroute: places that are moved");
    sbr_begin(&r, &who, "taxi ");
    T_EQ_INT(click(g, &r, 2, grid(1000, 500)), 0);
    T_EQ_INT(click(g, &r, 0, grid(500, 1000)), 0);
    T_EQ_STR(r.line, "taxi a c 9");
    T_ASSERT(sbr_mark(g, &r, 0, &line[0]) == 1 && sbx_dist_ft(line[0], grid(1000, 500)) < 3.0);
    to = on(3, grid(4000, 400));
    T_EQ_INT(sbr_move_try(g, &r, 0, &to, &pc), 0);
    T_ASSERT(pc.npt > 1 && sbx_dist_ft(pc.pt[pc.from], grid(1000, 0)) < 3.0);
    T_EQ_STR(r.line, "taxi a c 9");
    T_EQ_INT(sbr_move(g, &r, 0, &to), 0);               /* and what comes after it goes on from there */
    T_EQ_STR(r.line, "taxi a d 9");
    T_EQ_INT(r.n, 2);
    T_EQ_INT(sbr_undo(g, &r), 0);
    T_EQ_STR(r.line, "taxi a c 9");
    T_EQ_INT(sbr_move(g, &r, 2, &to), -1);
    T_EQ_INT(sbr_move(g, &r, -1, &to), -1);
    T_EQ_INT(sbr_mark(g, &r, 2, &line[0]), 0);
    T_EQ_STR(r.line, "taxi a c 9");

    T_CASE("sbxroute: drawn");
    sbr_begin(&r, &who, "taxi ");
    T_EQ_INT(sbr_pen_down(g, &r, NULL, 1), 0);
    sbr_pen_to(g, &r, grid(120, -10), 60.0);
    sbr_pen_to(g, &r, grid(3900, 30), 60.0);
    sbr_pen_to(g, &r, grid(4020, 600), 60.0);
    T_EQ_INT(sbr_pen_shown(g, &r, &pc), 0);
    T_EQ_STR(pc.names, "A D");
    T_ASSERT(sbx_dist_ft(pc.pt[pc.npt - 1u], grid(4000, 600)) < 3.0);
    sbr_pen_to(g, &r, grid(4020, 900), 60.0);
    sbr_pen_to(g, &r, grid(4020, 300), 60.0);           /* back: it gets shorter */
    sbr_pen_to(g, &r, grid(4600, 380), 60.0);           /* near nothing */
    T_EQ_INT(sbr_pen_shown(g, &r, &pc), 0);
    T_ASSERT(sbx_dist_ft(pc.pt[pc.npt - 1u], grid(4000, 300)) < 20.0);
    T_EQ_STR(r.line, "taxi ");
    T_EQ_INT(sbr_pen_up(g, &r, NULL), 0);
    T_ASSERT(to_point(r.line, "taxi a d", grid(4000, 300), 20.0));
    T_EQ_INT(sbr_pen_down(g, &r, NULL, 0), 0);          /* on from there */
    sbr_pen_to(g, &r, grid(4000, 990), 60.0);
    to = on(0, grid(5000, 1000));
    T_EQ_INT(sbr_pen_up(g, &r, &to), 0);                /* let go on the runway */
    T_EQ_STR(r.line, "taxi a d 27");
    T_EQ_INT(sbr_undo(g, &r), 0);                       /* all of that at once */
    T_ASSERT(to_point(r.line, "taxi a d", grid(4000, 300), 20.0));
    memcpy(was, r.line, sizeof was);
    T_EQ_INT(sbr_pen_down(g, &r, NULL, 0), 0);
    sbr_pen_to(g, &r, grid(4000, 700), 60.0);
    sbr_pen_cancel(&r);
    T_EQ_INT(sbr_pen_shown(g, &r, &pc), -1);
    T_EQ_INT(sbr_pen_up(g, &r, NULL), -1);
    T_EQ_INT(sbr_pen_down(g, &r, NULL, 0), 0);
    T_EQ_INT(sbr_pen_up(g, &r, NULL), SBR_NOTHING);             /* nothing was drawn */
    T_EQ_STR(r.line, was);
    sbr_end(&r);
    T_EQ_INT(sbr_pen_down(g, &r, NULL, 0), -1);         /* no route: nothing happens */
    T_EQ_INT(click(g, &r, 1, grid(0, 0)), -1);
    sbr_free(g);
    sbx_apt_free(&a);
}

/* ---- the same on the airport of the manual ------------------------------------------------ */

static int apt_read(sbx_apt *a)
{
    size_t n;
    char *z = t_read_file("docs/examples/sweatbox/EIDW.airport.json", &n);
    sbx_issues is;
    int ok;
    if (z == NULL)
        return -1;
    sbx_issues_init(&is);
    ok = sbx_airport_read(slice_make(z, n), a, &is, NULL);
    free(z);
    return ok;
}

/* In the middle of its longest piece, as somebody clicks who sees the whole airport. */
static sbr_place middle(const sbx_apt *a, const char *name)
{
    sbr_place p = {SBR_POINT, {0.0, 0.0}};
    double best = -1.0;
    size_t i, k;
    for (i = 0; i < a->ns; i++)
        for (k = 0; a->s[i].kind == SBX_TAXIWAY && strcmp(a->s[i].name, name) == 0 && k + 1u < a->s[i].npt; k++)
            if (sbx_dist_ft(a->s[i].pt[k], a->s[i].pt[k + 1u]) > best) {
                best = sbx_dist_ft(a->s[i].pt[k], a->s[i].pt[k + 1u]);
                p.surface = (int)i;
                p.at.lat = (a->s[i].pt[k].lat + a->s[i].pt[k + 1u].lat) / 2.0;
                p.at.lon = (a->s[i].pt[k].lon + a->s[i].pt[k + 1u].lon) / 2.0;
            }
    T_ASSERT(p.surface != SBR_POINT);
    return p;
}

static sbr_who at_stand(const sbx_apt *a, const char *name)
{
    int i = sbx_apt_find(a, SBX_PARKING, name, NULL);
    T_ASSERT(i >= 0);
    return jet(a->s[i].pt[0], "", a->s[i].heading);
}

/* Where the line leads when it is sent: its length, and its end. < 0: nowhere. */
static double sent(const sbx_apt *a, const sbr_who *who, const char *line, sbx_pt *end)
{
    sbx_route p;
    char err[200];
    double ft;
    if (sbx_route_plan(a, who->ac.from, &who->ac, 0, line + 5, &p, TEXT_ENGLISH, err, sizeof err) != 0)
        return -1.0;
    ft = p.length_ft;
    *end = p.pt[p.npt - 1u];
    sbx_route_free(&p);
    return ft;
}

/* F1, F3 and M one after the other: once that went past each of them, round and back, 11354 ft in the end. */
static void test_dublin(void)
{
    static const struct { const char *name, *line; double least, most; } GO[] = {
        {"F1", "taxi f1", 1500, 1900}, {"F3", "taxi f3", 2200, 2700}, {"M", "taxi f3 fo n m", 8300, 8900}};
    sbx_apt a;
    sbr *g;
    sbr_route r;
    sbr_piece pc;
    sbr_who who;
    sbr_place to;
    sbx_pt end;
    size_t i;
    double ft;
    if (apt_read(&a) != 0) {
        T_ASSERT(0);
        return;
    }
    g = sbr_new(&a);
    T_ASSERT(g != NULL);
    who = at_stand(&a, "401R");
    memset(&r, 0, sizeof r);
    sbr_begin(&r, &who, "taxi ");
    for (i = 0; i < sizeof GO / sizeof GO[0]; i++) {
        to = middle(&a, GO[i].name);
        T_EQ_INT(sbr_try(g, &r, &to, &pc), 0);
        T_ASSERT(sbx_dist_ft(pc.pt[pc.npt - 1u], to.at) < 3.0);
        T_EQ_INT(sbr_click(g, &r, &to), 0);
        T_ASSERT(to_point(r.line, GO[i].line, to.at, 3.0));
        T_EQ_INT(r.exact, 1);
        ft = sent(&a, &who, r.line, &end);
        T_ASSERT(ft > GO[i].least && ft < GO[i].most);
        T_ASSERT(sbx_dist_ft(end, to.at) < 5.0); /* it stops where it was clicked */
        T_EQ_INT(sbr_shown(g, &r, &pc), 0);
        T_ASSERT(fabs(pc.ft - ft) < 400.0);
    }
    /* the manual's lesson */
    sbr_begin(&r, &who, "taxi ");
    to = middle(&a, "F1");
    T_EQ_INT(sbr_click(g, &r, &to), 0);
    to = middle(&a, "E1");
    T_EQ_INT(sbr_click(g, &r, &to), 0);
    T_ASSERT(to_point(r.line, "taxi f1 e1", to.at, 3.0));
    to.surface = sbx_apt_find(&a, SBX_RUNWAY, "28L", NULL);
    to.at = a.s[to.surface].pt[0];
    if (strcmp(a.s[to.surface].name, "28L") != 0)
        to.at = a.s[to.surface].pt[a.s[to.surface].npt - 1u];
    T_EQ_INT(sbr_settle(g, &r, &to, &pc), 0);    /* as the aircraft goes: pushed back first */
    T_ASSERT(pc.back > 0 && pc.from > pc.back && pc.from < pc.npt);
    T_EQ_INT(sbr_click(g, &r, &to), 0);
    T_EQ_STR(r.line, "taxi f1 e1 28l");
    T_ASSERT(sent(&a, &who, r.line, &end) > 0.0 && sbx_dist_ft(end, pc.pt[pc.npt - 1u]) < 3.0);
    sbr_begin(&r, &who, "taxi ");
    T_EQ_INT(sbr_settle(g, &r, &to, &pc), 0);
    T_ASSERT(pc.back > 0 && pc.from == 0);
    sbr_end(&r);
    sbr_free(g);
    sbx_apt_free(&a);
}

/* Anything at all: what is sent is what is drawn. */
static void test_dublin_any(void)
{
    static const char *const FROM[] = {"401R", "110R", "406C", "201", "412", "311L"};
    sbx_apt a;
    sbr *g;
    sbr_route r;
    sbr_piece pc;
    uint32_t x = 20261228u;
    int i, k, n = 0, exact = 0;
    if (apt_read(&a) != 0 || (g = sbr_new(&a)) == NULL) {
        T_ASSERT(0);
        return;
    }
    memset(&r, 0, sizeof r);
#define RND(m) ((int)((x = x * 1664525u + 1013904223u) >> 8) % (int)(m))
    for (i = 0; i < 60; i++) {
        sbr_who who = at_stand(&a, FROM[RND(6)]);
        sbr_begin(&r, &who, "taxi ");
        for (k = 0; k < 6; k++) {
            sbr_place to = {RND(a.ns), {0.0, 0.0}};
            const sbx_surface *s = &a.s[to.surface];
            char was[SBX_LINE_MAX + 1];
            sbx_pt end, mark;
            double u = (double)RND(100) / 100.0;
            int p = s->npt > 1u ? RND(s->npt - 1u) : 0, q = s->npt > 1u ? p + 1 : p, did;
            to.at.lat = s->pt[p].lat + u * (s->pt[q].lat - s->pt[p].lat);
            to.at.lon = s->pt[p].lon + u * (s->pt[q].lon - s->pt[p].lon);
            memcpy(was, r.line, sizeof was);
            switch (RND(8)) {
            case 0:
                did = sbr_undo(g, &r);
                break;
            case 1:
                did = r.n > 0 ? sbr_move(g, &r, RND(r.n), &to) : -1;
                break;
            case 2:
                p = RND(2);
                (void)sbr_pen_down(g, &r, p ? &to : NULL, RND(2));
                sbr_pen_to(g, &r, to.at, 100.0);
                sbr_pen_to(g, &r, a.s[RND(a.ns)].pt[0], 100.0);
                did = sbr_pen_up(g, &r, RND(2) ? &to : NULL);
                break;
            default:
                did = sbr_click(g, &r, &to);
            }
            T_ASSERT(strlen(r.line) <= SBX_LINE_MAX && strncmp(r.line, "taxi ", 5) == 0);
            if (did != 0)
                T_EQ_STR(r.line, was);
            if (r.n == 0)
                continue;
            T_EQ_INT(sbr_shown(g, &r, &pc), 0);
            T_ASSERT(sbr_mark(g, &r, r.n - 1, &mark) == 1 && sbx_dist_ft(mark, pc.pt[pc.npt - 1u]) < 3.0);
            n++;
            exact += r.exact;
            if (r.exact)
                T_ASSERT(sent(&a, &who, r.line, &end) > 0.0);
        }
    }
#undef RND
    T_ASSERT(n > 200 && exact * 100 >= n * 85);
    if (exact * 100 < n * 85)
        T_EQ_INT(exact, n);
    sbr_end(&r);
    sbr_free(g);
    sbx_apt_free(&a);
}

void suite_gui_sbxroute(void)
{
    T_CASE("sbxroute: clicks");
    test_route();
    T_CASE("sbxroute: onto a taxiway");
    test_route_onto();
    T_CASE("sbxroute: clicks at the manual's airport");
    test_dublin();
    T_CASE("sbxroute: anything there");
    test_dublin_any();
}
