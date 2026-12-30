/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The form for an IFR clearance without its window (gui/sbxclear.h): what it begins with, the command that comes of it, first and as a
 * correction, what it says about the climb, and what a controller has entered. */
#include <stdio.h>
#include <string.h>

#include "gui/sbxclear.h"
#include "harness.h"
#include "nav_world.h"
#include "suites.h"
#include "text/gui.h"
#include "text/sweatbox.h"

static v2_sbx_fms g_plan;

static v2_sbx_aircraft plane(void)
{
    v2_sbx_aircraft a;
    memset(&a, 0, sizeof a);
    snprintf(a.callsign, sizeof a.callsign, "EIN123");
    snprintf(a.type, sizeof a.type, "A320");
    snprintf(a.dep, sizeof a.dep, "EIDW");
    snprintf(a.arr, sizeof a.arr, "EGLL");
    snprintf(a.route, sizeof a.route, "LUMI1A LUMIX UX14 BANOR/N0450F350 DCT KUGAN");
    a.rules = 'I';
    a.on_ground = 1;
    a.cruise_ft = 35000;
    a.squawk = 1200;
    a.clearance = V2_SBX_CLR_WAITS;
    a.sid_top = 5000;
    a.sid_top_by = V2_SBX_TOP_AIRPORT;
    memset(&g_plan, 0, sizeof g_plan);
    snprintf(g_plan.dep, sizeof g_plan.dep, "EIDW");
    snprintf(g_plan.sid, sizeof g_plan.sid, "LUMI1A");
    return a;
}

static scl_seen seen(const v2_sbx_aircraft *a, const v2_sbx_fms *f)
{
    scl_seen s;
    s.a = a;
    s.f = f;
    s.here = "EIDW";
    s.set = NULL;
    s.no_data = 0;
    s.trans_ft = 5000;
    return s;
}

static void set(scl_form *f, int field, const char *z)
{
    size_t cap;
    char *t = scl_text(f, field, &cap);
    T_ASSERT(strlen(z) < cap);
    snprintf(t, cap, "%s", z);
}

/* The line of a form that begins as this aircraft has it, with one field changed (< 0: none). */
static const char *line(const v2_sbx_aircraft *a, const v2_sbx_fms *plan, scl_form *f, int rc)
{
    static char out[400];
    scl_seen s = seen(a, plan);
    scl_form was;
    sbx_clearance says, again;
    sbx_clr_bad bad;
    int field = -1;
    scl_of(&s, &was);
    T_EQ_INT(scl_line(f, &was, &s, out, sizeof out, &says, &bad, &field), rc);
    if (rc == SCL_OK) { /* the command takes it, and it says the same */
        char z[SBX_CLR_MAX + 1u];
        T_ASSERT(strncmp(out, "clr ", 4) == 0);
        T_EQ_INT(sbx_clr_read(out + 4, &again, NULL), 0);
        T_EQ_INT(sbx_clr_write(&says, z, sizeof z), 0);
        T_EQ_STR(out + 4, z);
        T_EQ_INT(again.has, says.has);
    } else
        T_EQ_STR(out, "");
    if (rc == SCL_WRONG)
        snprintf(out, sizeof out, "%d %d", field, bad.why);
    return out;
}

static const char *with(int field, const char *z, int rc)
{
    v2_sbx_aircraft a = plane();
    scl_seen s = seen(&a, &g_plan);
    scl_form f;
    scl_of(&s, &f);
    set(&f, field, z);
    return line(&a, &g_plan, &f, rc);
}

static const char *wrong_at(int field, int why)
{
    static char z[24];
    snprintf(z, sizeof z, "%d %d", field, why);
    return z;
}

static void test_begins(void)
{
    v2_sbx_aircraft a = plane();
    scl_seen s = seen(&a, &g_plan);
    scl_form f, g;
    T_CASE("sbxclear: who can get one");
    T_ASSERT(scl_may(&a));
    a.clearance = V2_SBX_CLR_OLD;
    T_ASSERT(!scl_may(&a));
    a.clearance = V2_SBX_CLR_NONE;
    T_ASSERT(!scl_may(&a));
    a.on_ground = 0; /* it can be cleared in the air as well */
    T_ASSERT(scl_may(&a));
    a.rules = 'V';
    T_ASSERT(!scl_may(&a));
    a = plane();

    T_CASE("sbxclear: what it begins with");
    scl_of(&s, &f);
    T_EQ_STR(f.departure[SCL_SID], "LUMI1A");
    T_ASSERT(scl_by(&f) == SCL_SID && scl_up(&f) == SCL_VIA);
    T_ASSERT(f.to[0] == '\0' && f.altitude[0] == '\0' && f.squawk[0] == '\0' && f.route[0] == '\0' && f.expect[0] == '\0');
    snprintf(g_plan.sid_trans, sizeof g_plan.sid_trans, "LUMIX");
    a.atc_squawk = 4321;
    a.atc_temp_ft = 5000; /* where the SID ends anyway */
    scl_of(&s, &f);
    T_EQ_STR(f.departure[SCL_SID], "LUMI1A.LUMIX");
    T_EQ_STR(f.squawk, "4321");
    T_EQ_STR(f.altitude, "");
    a.atc_temp_ft = 8000;
    a.atc_squawk = 7700; /* nobody is cleared for that */
    scl_of(&s, &f);
    T_EQ_STR(f.altitude, "FL80");
    T_EQ_STR(f.squawk, "");
    s.f = NULL;
    scl_of(&s, &f);
    T_ASSERT(scl_by(&f) == SCL_NOT_SAID && scl_up(&f) == SCL_MAINTAIN);

    T_CASE("sbxclear: what it is cleared for already comes first");
    a.clearance = V2_SBX_CLR_GIVEN;
    snprintf(a.clr, sizeof a.clr, "to LUMIX efc 1432 rwy 28R hdg 90 left cvia 10000 xalt xspd LUMIX KUGAN expect FL350 10 sq 0012 freq 124.3 rte KUGAN UX14 BANOR filed");
    scl_of(&s, &f);
    T_EQ_STR(f.to, "LUMIX");
    T_EQ_STR(f.until, "1432");
    T_EQ_STR(f.runway, "28R");
    T_ASSERT(f.by == SCL_VECTORS);
    T_EQ_STR(f.departure[SCL_VECTORS], "090L");
    T_EQ_STR(f.altitude, "10000");
    T_EQ_STR(f.no_alts, "ALL");
    T_EQ_STR(f.no_speeds, "LUMIX KUGAN");
    T_EQ_STR(f.expect, "FL350");
    T_EQ_STR(f.minutes, "10");
    T_EQ_STR(f.squawk, "0012");
    T_EQ_STR(f.frequency, "124.3");
    T_EQ_STR(f.route, "KUGAN UX14 BANOR");
    g = f;
    (void)line(&a, NULL, &g, SCL_NOTHING);
    snprintf(a.clr, sizeof a.clr, "rh cm 5000");
    scl_of(&s, &f);
    T_ASSERT(f.up == SCL_MAINTAIN && f.by == SCL_VECTORS);
    T_EQ_STR(f.departure[SCL_VECTORS], "RWY");
    snprintf(a.clr, sizeof a.clr, "own unr FL80");
    scl_of(&s, &f);
    T_ASSERT(f.up == SCL_UNRESTRICTED && f.by == SCL_DIRECT);
    T_EQ_STR(f.departure[SCL_DIRECT], "");
    snprintf(a.clr, sizeof a.clr, "vectors");
    scl_of(&s, &f);
    T_ASSERT(f.by == SCL_VECTORS && f.departure[SCL_VECTORS][0] == '\0');
}

static void test_first(void)
{
    v2_sbx_aircraft a = plane();
    scl_seen s = seen(&a, &g_plan);
    scl_form f;
    T_CASE("sbxclear: the first clearance");
    T_EQ_STR(with(SCL_SQUAWK, "4321", SCL_OK), "clr sid LUMI1A cvia sq 4321");
    T_EQ_STR(with(SCL_ALTITUDE, "10000", SCL_OK), "clr sid LUMI1A cvia 10000");
    T_EQ_STR(with(SCL_ALTITUDE, " fl80 ", SCL_OK), "clr sid LUMI1A cvia FL80");
    T_EQ_STR(with(SCL_ALTITUDE, "050", SCL_OK), "clr sid LUMI1A cvia 5000");
    T_EQ_STR(with(SCL_ALTITUDE, "a045", SCL_OK), "clr sid LUMI1A cvia 4500");
    T_EQ_STR(with(SCL_ALTITUDE, "900m", SCL_OK), "clr sid LUMI1A cvia 900m");
    T_EQ_STR(with(SCL_TO, "egll", SCL_OK), "clr to EGLL sid LUMI1A cvia");
    T_EQ_STR(with(SCL_UNTIL, "1432", SCL_OK), "clr sid LUMI1A cvia"); /* it stands there only with a limit */
    T_EQ_STR(with(SCL_RUNWAY, "28r", SCL_OK), "clr rwy 28R sid LUMI1A cvia");
    T_EQ_STR(with(SCL_MINUTES, "10", SCL_OK), "clr sid LUMI1A cvia expect FL350 10"); /* its cruising level */
    T_EQ_STR(with(SCL_EXPECT, "fl370", SCL_OK), "clr sid LUMI1A cvia expect FL370");
    T_EQ_STR(with(SCL_FREQUENCY, "124.3", SCL_OK), "clr sid LUMI1A cvia freq 124.3");
    T_EQ_STR(with(SCL_NO_ALTS, "all", SCL_OK), "clr sid LUMI1A cvia xalt");
    T_EQ_STR(with(SCL_NO_SPEEDS, "lumix kugan", SCL_OK), "clr sid LUMI1A cvia xspd LUMIX KUGAN");
    T_EQ_STR(with(SCL_ROUTE, "kugan ux14 banor", SCL_OK), "clr sid LUMI1A cvia rte KUGAN UX14 BANOR filed"); /* BANOR is filed */
    T_EQ_STR(with(SCL_ROUTE, "kugan ux14 tevka", SCL_OK), "clr sid LUMI1A cvia rte KUGAN UX14 TEVKA");       /* all of it is new */
    T_EQ_STR(with(SCL_ROUTE, "tevka filed", SCL_OK), "clr sid LUMI1A cvia rte TEVKA filed");

    T_CASE("sbxclear: how it departs, by the choice or by what is typed");
    T_EQ_STR(with(SCL_DEPARTURE, "topa2t.tevka", SCL_OK), "clr sid TOPA2T.TEVKA cvia");
    T_EQ_STR(with(SCL_DEPARTURE, "270", SCL_OK), "clr hdg 270");
    T_EQ_STR(with(SCL_DEPARTURE, "l270", SCL_OK), "clr hdg 270 left");
    T_EQ_STR(with(SCL_DEPARTURE, "090r", SCL_OK), "clr hdg 090 right");
    T_EQ_STR(with(SCL_DEPARTURE, "rwy", SCL_OK), "clr rh");
    scl_of(&s, &f);
    f.by = SCL_VECTORS;
    T_EQ_STR(line(&a, &g_plan, &f, SCL_OK), "clr vectors");
    set(&f, SCL_ALTITUDE, "5000");
    T_EQ_STR(line(&a, &g_plan, &f, SCL_OK), "clr vectors cm 5000"); /* no SID, so there is none to climb by */
    f.by = SCL_DIRECT;
    T_EQ_STR(line(&a, &g_plan, &f, SCL_OK), "clr own cm 5000");
    set(&f, SCL_DEPARTURE, "kugan");
    f.up = SCL_UNRESTRICTED;
    T_EQ_STR(line(&a, &g_plan, &f, SCL_OK), "clr direct KUGAN unr 5000");
    s.f = NULL; /* a plan without a SID */
    scl_of(&s, &f);
    T_EQ_STR(line(&a, NULL, &f, SCL_OK), "clr rte filed");
    set(&f, SCL_DEPARTURE, "lumi1a");
    T_EQ_STR(line(&a, NULL, &f, SCL_OK), "clr sid LUMI1A cvia");
    set(&f, SCL_DEPARTURE, "lumix");
    T_EQ_STR(line(&a, NULL, &f, SCL_OK), "clr direct LUMIX");
    set(&f, SCL_DEPARTURE, "");
    set(&f, SCL_SQUAWK, "4321");
    T_EQ_STR(line(&a, NULL, &f, SCL_OK), "clr sq 4321");
    s.f = &g_plan;
    scl_of(&s, &f);
    f.up = SCL_MAINTAIN;
    set(&f, SCL_ALTITUDE, "5000");
    set(&f, SCL_NO_SPEEDS, "all");
    T_EQ_STR(line(&a, &g_plan, &f, SCL_OK), "clr sid LUMI1A cm 5000 xspd");

    T_CASE("sbxclear: a field that is wrong is named, with the reason");
    T_EQ_STR(with(SCL_SQUAWK, "4381", SCL_WRONG), wrong_at(SCL_SQUAWK, SBX_CLR_SQUAWK_WHAT));
    T_EQ_STR(with(SCL_SQUAWK, "7600", SCL_WRONG), wrong_at(SCL_SQUAWK, SBX_CLR_SQUAWK_EMERGENCY));
    T_EQ_STR(with(SCL_ALTITUDE, "4321", SCL_WRONG), wrong_at(SCL_ALTITUDE, SBX_CLR_ALTITUDE_ODD));
    T_EQ_STR(with(SCL_ALTITUDE, "high", SCL_WRONG), wrong_at(SCL_ALTITUDE, SBX_CLR_WORD));
    T_EQ_STR(with(SCL_ALTITUDE, "5000 sq 1", SCL_WRONG), wrong_at(SCL_ALTITUDE, SBX_CLR_SQUAWK_WHAT));
    T_EQ_STR(with(SCL_ALTITUDE, "5000 own", SCL_WRONG), wrong_at(SCL_ALTITUDE, SBX_CLR_WORD)); /* that is another field's */
    T_EQ_STR(with(SCL_RUNWAY, "44", SCL_WRONG), wrong_at(SCL_RUNWAY, SBX_CLR_RUNWAY_WHAT));
    T_EQ_STR(with(SCL_DEPARTURE, "lumi1a own", SCL_WRONG), wrong_at(SCL_DEPARTURE, SBX_CLR_TWICE));
    T_EQ_STR(with(SCL_DEPARTURE, "999", SCL_WRONG), wrong_at(SCL_DEPARTURE, SBX_CLR_HEADING_WHAT));
    T_EQ_STR(with(SCL_EXPECT, "soon", SCL_WRONG), wrong_at(SCL_EXPECT, SBX_CLR_EXPECT_WHAT));
    T_EQ_STR(with(SCL_MINUTES, "99", SCL_WRONG), wrong_at(SCL_MINUTES, SBX_CLR_MINUTES));
    T_EQ_STR(with(SCL_FREQUENCY, "88", SCL_WRONG), wrong_at(SCL_FREQUENCY, SBX_CLR_FREQUENCY_WHAT));
    scl_of(&s, &f);
    set(&f, SCL_TO, "lumix");
    set(&f, SCL_UNTIL, "2575");
    T_EQ_STR(line(&a, &g_plan, &f, SCL_WRONG), wrong_at(SCL_UNTIL, SBX_CLR_TIME));
    set(&f, SCL_UNTIL, "1432");
    T_EQ_STR(line(&a, &g_plan, &f, SCL_OK), "clr to LUMIX efc 1432 sid LUMI1A cvia");
    f.up = SCL_UNRESTRICTED;
    T_EQ_STR(line(&a, &g_plan, &f, SCL_WRONG), wrong_at(SCL_ALTITUDE, SBX_CLR_ALTITUDE_MISSING));
}

static const char *amended(const char *clr, int field, const char *z, int rc)
{
    v2_sbx_aircraft a = plane();
    scl_seen s = seen(&a, &g_plan);
    scl_form f;
    a.clearance = V2_SBX_CLR_GIVEN;
    snprintf(a.clr, sizeof a.clr, "%s", clr);
    scl_of(&s, &f);
    if (field >= 0)
        set(&f, field, z);
    return line(&a, &g_plan, &f, rc);
}

static void test_amends(void)
{
    static const char ALL[] = "to LUMIX efc 1432 rwy 28R sid LUMI1A cvia 10000 xspd LUMIX expect FL350 10 sq 4321 freq 118.075 rte KUGAN UX14 BANOR filed";
    T_CASE("sbxclear: a correction says only what is another");
    (void)amended(ALL, -1, "", SCL_NOTHING);
    T_EQ_STR(amended(ALL, SCL_SQUAWK, "4322", SCL_OK), "clr sq 4322");
    (void)amended(ALL, SCL_SQUAWK, "4321 ", SCL_NOTHING);
    T_EQ_STR(amended(ALL, SCL_ALTITUDE, "12000", SCL_OK), "clr cvia 12000 xspd LUMIX"); /* a new altitude alone would bring the speeds back */
    T_EQ_STR(amended(ALL, SCL_NO_SPEEDS, "", SCL_OK), "clr cvia 10000");
    T_EQ_STR(amended(ALL, SCL_ALTITUDE, "", SCL_OK), "clr cvia xspd LUMIX"); /* to the top altitude again */
    T_EQ_STR(amended(ALL, SCL_TO, "", SCL_OK), "clr to off");
    T_EQ_STR(amended(ALL, SCL_UNTIL, "", SCL_OK), "clr to LUMIX efc off");
    T_EQ_STR(amended(ALL, SCL_UNTIL, "1500", SCL_OK), "clr to LUMIX efc 1500");
    T_EQ_STR(amended(ALL, SCL_RUNWAY, "", SCL_OK), "clr rwy off");
    T_EQ_STR(amended(ALL, SCL_FREQUENCY, "", SCL_OK), "clr freq off");
    T_EQ_STR(amended(ALL, SCL_ROUTE, "", SCL_OK), "clr rte filed");
    T_EQ_STR(amended(ALL, SCL_MINUTES, "", SCL_OK), "clr expect FL350");
    T_EQ_STR(amended(ALL, SCL_EXPECT, "FL370", SCL_OK), "clr expect FL370 10");
    T_EQ_STR(amended("rte filed", SCL_SQUAWK, "4321", SCL_OK), "clr sq 4321"); /* the SID stands there because it is filed */
    T_EQ_STR(amended("rte filed", SCL_ALTITUDE, "6000", SCL_OK), "clr cvia 6000");
    T_EQ_STR(amended("sq 4321", SCL_DEPARTURE, "topa2t", SCL_OK), "clr sid TOPA2T");
}

static void test_follows(void)
{
    v2_sbx_aircraft a = plane();
    scl_seen s = seen(&a, &g_plan);
    scl_form was, now, is;
    char z[80];
    T_CASE("sbxclear: what nobody has changed stays up to date");
    scl_of(&s, &was);
    now = was;
    set(&now, SCL_ALTITUDE, "6000");
    a.atc_squawk = 4321; /* while the form is open, the student enters these */
    a.atc_temp_ft = 7000;
    snprintf(g_plan.sid, sizeof g_plan.sid, "TOPA2T");
    scl_of(&s, &is);
    T_ASSERT(!scl_same(&was, &is));
    scl_follow(&now, &was, &is);
    T_EQ_STR(now.squawk, "4321");
    T_EQ_STR(now.altitude, "6000");
    T_EQ_STR(now.departure[SCL_SID], "TOPA2T");

    T_CASE("sbxclear: what a controller entered that is something else");
    scl_differs(&now, &s, z, sizeof z);
    T_EQ_STR(z, "FL070");
    set(&now, SCL_SQUAWK, "4322");
    scl_differs(&now, &s, z, sizeof z);
    T_ASSERT(strstr(z, "4321") != NULL && strstr(z, "FL070") != NULL);
    scl_take(&now, &s);
    T_EQ_STR(now.squawk, "4321");
    T_EQ_STR(now.altitude, "FL70");
    scl_differs(&now, &s, z, sizeof z);
    T_EQ_STR(z, "");
    set(&now, SCL_ALTITUDE, "");
    scl_differs(&now, &s, z, sizeof z); /* another SID than the one whose top altitude is known */
    a.atc_squawk = a.atc_temp_ft = 0;
    scl_differs(&now, &s, z, sizeof z);
    T_EQ_STR(z, "");
}

/* With navigation data: the SID has to be for the runway. */
static void test_runway(void)
{
    v2_sbx_aircraft a = plane();
    const sbx_nav *n = nav_world();
    scl_seen s;
    scl_form f, was;
    sbx_clearance says;
    sbx_clr_bad bad;
    char out[400], why[200], want[200];
    int field = -1;
    T_CASE("sbxclear: a SID that is not for the runway");
    snprintf(a.dep, sizeof a.dep, "XXDB");
    snprintf(g_plan.dep, sizeof g_plan.dep, "XXDB");
    s = seen(&a, &g_plan);
    s.set = n;
    scl_of(&s, &was);
    f = was;
    T_EQ_INT(scl_line(&f, &was, &s, out, sizeof out, &says, &bad, &field), SCL_OK); /* nobody knows the runway */
    snprintf(g_plan.rwy_dep, sizeof g_plan.rwy_dep, "16"); /* its plan is a guess */
    T_EQ_INT(scl_line(&f, &was, &s, out, sizeof out, &says, &bad, &field), SCL_OK);
    snprintf(a.runway, sizeof a.runway, "16"); /* it taxies there */
    T_EQ_INT(scl_line(&f, &was, &s, out, sizeof out, &says, &bad, &field), SCL_WRONG);
    g_plan.rwy_dep[0] = '\0';
    snprintf(a.runway, sizeof a.runway, "28R");
    T_EQ_INT(scl_line(&f, &was, &s, out, sizeof out, &says, &bad, &field), SCL_OK);
    set(&f, SCL_RUNWAY, "16");
    T_EQ_INT(scl_line(&f, &was, &s, out, sizeof out, &says, &bad, &field), SCL_WRONG);
    T_EQ_INT(field, SCL_DEPARTURE);
    sbx_clr_why(text_lang_now, &bad, why, sizeof why);
    (void)text_snprintf(want, sizeof want, T(sweatbox_fms_not_for_runway), "LUMI1A", "16");
    T_EQ_STR(why, want);
    set(&f, SCL_DEPARTURE, "lumi9x"); /* one that is not in the data: that is not said here */
    T_EQ_INT(scl_line(&f, &was, &s, out, sizeof out, &says, &bad, &field), SCL_OK);
    set(&f, SCL_DEPARTURE, "rosd2c");
    T_EQ_INT(scl_line(&f, &was, &s, out, sizeof out, &says, &bad, &field), SCL_OK);
    set(&f, SCL_DEPARTURE, "lumi1a");
    a.on_ground = 0; /* it has left, whatever runway that was */
    T_EQ_INT(scl_line(&f, &was, &s, out, sizeof out, &says, &bad, &field), SCL_OK);
    sbx_nav_drop(n);

    T_CASE("sbxclear: in the air an empty form says nothing");
    a.clearance = V2_SBX_CLR_NONE;
    scl_of(&s, &was);
    f = was;
    T_EQ_INT(scl_line(&f, &was, &s, out, sizeof out, &says, &bad, &field), SCL_NOTHING);
}

static const char *does(int up, const char *alt, const char *no_alts)
{
    static char z[160];
    v2_sbx_aircraft a = plane();
    scl_seen s = seen(&a, &g_plan);
    scl_form f;
    scl_of(&s, &f);
    f.up = up;
    set(&f, SCL_ALTITUDE, alt);
    set(&f, SCL_NO_ALTS, no_alts);
    scl_does(&f, &s, z, sizeof z);
    return z;
}

#define SAYS(is, ...) \
    do { \
        char says_[160]; \
        (void)text_snprintf(says_, sizeof says_, __VA_ARGS__); \
        T_EQ_STR(is, says_); \
    } while (0)

static void test_does(void)
{
    v2_sbx_aircraft a = plane();
    scl_seen s = seen(&a, NULL);
    scl_form f;
    char z[160];
    T_CASE("sbxclear: what it does then");
    s.trans_ft = 0;
    SAYS(does(SCL_VIA, "", ""), T(gui_sweatbox_clearance_does_via), "5000 ft", "LUMI1A"); /* the top altitude that it has */
    SAYS(does(SCL_VIA, "fl100", ""), T(gui_sweatbox_clearance_does_via), "FL100", "LUMI1A");
    SAYS(does(SCL_VIA, "fl100", "all"), T(gui_sweatbox_clearance_does_less), "FL100", "LUMI1A");
    SAYS(does(SCL_MAINTAIN, "3000", ""), T(gui_sweatbox_clearance_does_maintain), "3000 ft", "LUMI1A");
    SAYS(does(SCL_UNRESTRICTED, "3000", ""), T(gui_sweatbox_clearance_does_free), "3000 ft", "LUMI1A");
    T_EQ_STR(does(SCL_VIA, "4321", ""), ""); /* no altitude */
    scl_of(&s, &f);
    scl_does(&f, &s, z, sizeof z);
    T_EQ_STR(z, "");
    set(&f, SCL_ALTITUDE, "4000");
    scl_does(&f, &s, z, sizeof z);
    SAYS(z, T(gui_sweatbox_clearance_does_plain), "4000 ft");
    set(&f, SCL_ALTITUDE, "");
    set(&f, SCL_DEPARTURE, "topa2t.tevka");
    scl_does(&f, &s, z, sizeof z);
    SAYS(z, T(gui_sweatbox_clearance_does_top), "TOPA2T");

    s.no_data = 1;
    scl_does(&f, &s, z, sizeof z);
    T_EQ_STR(z, T(sweatbox_clearance_no_data));

    T_CASE("sbxclear: a step of its altitude");
    scl_of(&s, &f);
    scl_step(&f, &s, 1);
    T_EQ_STR(f.altitude, "5000");
    scl_step(&f, &s, 1);
    T_EQ_STR(f.altitude, "6000");
    scl_step(&f, &s, -1);
    scl_step(&f, &s, -1);
    T_EQ_STR(f.altitude, "4500");
}

void suite_gui_sbxclear(void)
{
    test_begins();
    test_first();
    test_amends();
    test_follows();
    test_runway();
    test_does();
}
