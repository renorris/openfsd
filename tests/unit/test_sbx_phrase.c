/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What controllers say, typed as they say it (sweatbox/phrase.h): which commands that is, and what the aircraft does then. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/cmd.h"
#include "sweatbox/fms.h"
#include "sweatbox/internal.h"

static sbx_sim *world(uint64_t seed)
{
    sbx_apt a;
    sbx_sim *s;
    const sbx_nav *n = nav_world();
    T_EQ_INT(nav_world_apt(&a), 0);
    s = play_start_on(&a, seed);
    sbx_apt_free(&a);
    T_ASSERT(n != NULL);
    sbx_sim_set_nav(s, n, "world");
    sbx_nav_drop(n);
    return s;
}

/* All commands of a line, as the server and the client take it apart, with " | " between them. "?": it asks or does not know. */
static void apart(const char *line, char *out, size_t cap)
{
    char one[SBX_LINE_MAX + 1], z[SBX_PLAIN_MAX], why[SAY_MAX];
    const char *p = line;
    size_t n = 0;
    out[0] = '\0';
    while (p != NULL && n + 8u < cap) {
        int rc;
        p = sbx_cmd_split(p, one, sizeof one);
        if (one[0] == '\0')
            continue;
        rc = sbx_cmd_plain(one, z, sizeof z);
        t_checks++;
        if (rc < 0 && !sbx_cmd_why(one, TEXT_ENGLISH, why, sizeof why))
            t_fail(__FILE__, __LINE__, "\"%s\" is not clear, and nothing says why", one);
        n += (size_t)text_snprintf(out + n, cap - n, "%s%s", n > 0 ? " | " : "", rc < 0 ? "?" : z);
    }
}

typedef struct {
    const char *said, *want;
} said;

static void all(const said *v, size_t n)
{
    char got[900];
    size_t i;
    for (i = 0; i < n; i++) {
        apart(v[i].said, got, sizeof got);
        t_checks++;
        if (strcmp(got, v[i].want) != 0)
            t_fail(__FILE__, __LINE__, "\"%s\" is \"%s\", want \"%s\"", v[i].said, got, v[i].want);
    }
}
#define ALL(v) all((v), sizeof(v) / sizeof(v)[0])

static void test_flying(void)
{
    static const said where[] = {
        {"fly heading 270", "fh 270"}, {"heading 270", "fh 270"}, {"fly heading two seven zero", "fh 270"},
        {"turn left heading 180", "tl 180"}, {"left heading 180", "tl 180"}, {"come left heading 180", "tl 180"}, {"turn right 270", "tr 270"},
        {"left 270", "tl 270"}, {"turn left heading niner zero", "tl 90"}, {"turn left heading 020", "tl 020"}, {"turn left heading 360", "tl 360"},
        {"turn left 20 degrees", "tld 20"}, {"turn 20 degrees left", "tld 20"}, {"20 degrees right", "trd 20"},
        {"fly runway heading", "fh rh"}, {"fly present heading", "fph"}, {"stop turn", "fph"},
        {"cleared direct LUMIX", "dct LUMIX"}, {"proceed direct lumix", "dct lumix"}, {"direct LUMIX when able", "dct LUMIX"},
        {"proceed direct lumix, then resume own navigation", "dct lumix onc"}, {"turn left direct lumix", "tl lumix"},
        {"resume own navigation", "rejoin"}, {"proceed on course", "rejoin"}, {"resume the LUMI2R arrival", "rejoin LUMI2R"}, {"rejoin the departure", "rejoin"},
        {"join the localizer", "loc"}, {"intercept the runway 28L localizer", "loc 28L"}, {"intercept the DUB 280 radial", "radial DUB 280"},
        {"hold at lumix", "hfix lumix"}, {"hold north of LUMIX as published", "hfix LUMIX published"}, {"hold at present position", "hhere"},
        {"hold east of LUMIX, left turns, 2 minute legs", "hfix LUMIX 270 l 2min"}, {"leave the hold", "xhold"}, {"cancel holding instructions", "xhold"}, {"remove the hold at LUMIX", "xhold LUMIX"},
    };
    static const said high[] = {
        {"climb and maintain 5000", "cm 5000 climb"}, {"climb and maintain 5,000 feet", "cm 5000 climb"}, {"descend and maintain FL240", "cm FL240 descend"},
        {"descend and maintain flight level 240", "cm fl240 descend"}, {"climb to 5000", "cm 5000 climb"}, {"climb and maintain one zero thousand", "cm 10000 climb"},
        {"climb and maintain two four thousand five hundred", "cm 24500 climb"}, {"maintain 5000", "cm 5000"}, {"up to 6000", "cm 6000"},
        {"amend altitude, maintain 7000", "cm 7000"}, {"stop climb at 5000", "cm 5000"}, {"descend now to 4000", "cm 4000 now descend"}, {"level off", "level"},
        {"expedite climb", "exp"}, {"expedite", "exp"}, {"expedite climb through 6000", "exp through 6000"},
        {"descend at pilot's discretion, maintain 5000", "pd 5000"}, {"descend and maintain 5000 at pilot's discretion", "pd 5000"}, {"when ready descend and maintain 5000", "pd 5000"},
        {"climb via the SID", "cvia"}, {"climb via SID except maintain 5000", "cvia 5000"}, {"descend via the LUMI2R arrival", "dvia LUMI2R"},
        {"descend via the LUMI2R arrival except maintain 5000", "dvia LUMI2R 5000"},
        {"cross LUMIX at 5000", "cfix LUMIX 5000"}, {"cross LUMIX at or above 5000", "cfix LUMIX above 5000"}, {"cross LUMIX 250kt", "cfix LUMIX 250kt"}, {"cross LUMIX 250 knots", "cfix LUMIX 250kt"}, {"cross LUMIX at 250 knots", "cfix LUMIX 250kt"},
        {"cross LUMIX at and maintain 5000", "cm 5000 by LUMIX"}, {"cross 10 miles before LUMIX at 9000", "cfix 10nm before LUMIX 9000"},
        {"delete altitude restrictions", "xalt"},
    };
    static const said fast[] = {
        {"maintain 250 knots", "spd 250"}, {"maintain 250 knots or greater", "spd 250 or greater"}, {"do not exceed 210 knots", "spd 210 or less"},
        {"reduce speed to 180", "spd 180"}, {"slow to 180", "spd 180"}, {"slow down to 180", "spd 180"}, {"increase speed to 210 knots", "spd 210"},
        {"reduce speed 20 knots", "spd -20"}, {"increase speed 20 knots", "spd +20"}, {"speed 180 until 5 mile final", "spd 180 until 5"},
        {"maintain 180 knots until five mile final", "spd 180 until 5"}, {"maintain present speed", "spd present"},
        /* back to the published speeds, or without them */
        {"resume normal speed", "rns"}, {"resume published speed", "rns"}, {"comply with speed restrictions", "rns"},
        {"speed your discretion", "xspd"}, {"speed at your discretion", "xspd"}, {"speed is your discretion", "xspd"}, {"speed is yours", "xspd"},
        {"no speed restrictions", "spd high"}, {"no atc speed restrictions", "spd high"}, {"high speed approved", "spd high"}, {"delete speed restrictions", "xspd"}, {"cancel speed restrictions", "xspd"},
        {"reduce to final approach speed", "fas"}, {"maintain slowest practical speed", "slowest"}, {"maintain maximum forward speed", "fastest"},
        {"best forward speed", "fastest"}, {"maintain mach .78", "mach .78"},
    };
    T_CASE("spoken: where to fly");
    ALL(where);
    T_CASE("spoken: how high");
    ALL(high);
    T_CASE("spoken: how fast");
    ALL(fast);
}

/* A whole IFR clearance is one command. */
static void test_clearance(void)
{
    static const said v[] = {
        {"cleared to Shannon airport, LUMIX THREE departure, then as filed, climb via SID except maintain one zero thousand, expect flight level three five zero "
         "one zero minutes after departure, squawk 4321",
         "clr to off sid LUMIX3 filed cvia 10000 expect fl350 10 sq 4321"},
        {"cleared to the Chicago O'Hare international airport, LUMI2 departure, TEVKA transition, then as filed, maintain five thousand, expect flight level three seven zero, "
         "five minutes after departure, departure frequency one two four point three, squawk one zero four two",
         "clr to off sid LUMI2.TEVKA filed cm 5000 expect fl370 5 freq 124.3 sq 1042"},
        {"cleared to Frankfurt via LUMIX one alfa departure, flight planned route, runway two eight right, climb via SID to flight level eight zero, squawk 4321",
         "clr to off sid LUMIX1a filed rwy 28r cvia fl80 sq 4321"},
        {"cleared to KSFO airport, fly runway heading, radar vectors LUMIX, then as filed, climb and maintain 4000, squawk 4321", "clr to off rh rte LUMIX filed cm 4000 sq 4321"},
        {"cleared to Shannon via A1, WICKEN 3 delta departure, squawk 5501", "clr to off sid WICKEN3d sq 5501 rte A1"},
        {"cleared to destination, LUMI1A departure, climb to altitude 5000 feet, QNH 1013, squawk 4321, when airborne contact Dublin radar on 121.1",
         "clr to off sid LUMI1A climb 5000 sq 4321 freq 121.1"},
        {"cleared to EINN, radar vectors, maintain 3000, squawk 4321", "clr to EINN vectors cm 3000 sq 4321"},
        {"cleared to LUMIX, LUMI1A departure, hold as published, expect further clearance 1432, climb via SID, squawk 4321", "clr to LUMIX sid LUMI1A efc 1432 cvia sq 4321"},
        {"cleared to LUMIX, LUMI1A departure, climb via SID", "clr to LUMIX sid LUMI1A cvia"},
        {"cleared as filed, squawk 4321", "clr filed sq 4321"},
        {"cleared to Shannon airport, after departure turn left heading 090, radar vectors, climb unrestricted to 6000, squawk 4321", "clr to off hdg 090 l unr 6000 sq 4321"},
        {"cleared to Shannon airport, LUMI1A departure, climb via SID to 9000, cancel speed restrictions at DB402, cancel level restrictions, squawk 4321",
         "clr to off sid LUMI1A cvia 9000 xspd DB402 xalt sq 4321"},
        {"cleared to Shannon airport, LUMI1A departure, climb via SID to 9000, cancel level and speed restrictions at DB402 DB403, squawk 4321",
         "clr to off sid LUMI1A cvia 9000 xalt DB402 DB403 xspd DB402 DB403 sq 4321"},
        {"cleared to Shannon airport via LUMIX UX14 BANOR then as filed, climb via SID", "clr to off rte LUMIX UX14 BANOR filed cvia"},
        {"cleared to Shannon airport direct LUMIX then as filed, maintain 5000", "clr to off direct LUMIX filed cm 5000"},
        /* and what was no clearance before is none now */
        {"cleared to LUMIX, hold east of LUMIX as published", "?"}, {"cleared to land", "cl"}, {"cleared to LUMIX, hold as published", "hfix LUMIX published"},
        {"cleared LUMI1A departure, climb via SID", "sid LUMI1A | cvia"}, {"cleared as filed", "asfiled"}, {"cleared direct LUMIX, then as filed", "dct LUMIX onc"},
        {"cleared to Shannon airport, make it quick, squawk 4321", "?"}, {"expect FL350 10 minutes after departure", ""},
    };
    T_CASE("spoken: an IFR clearance");
    ALL(v);
}

static void test_airport(void)
{
    static const said v[] = {
        {"cleared ILS runway 27 approach", "app ILS 27"}, {"cleared for the ILS runway 28L approach", "app ILS 28L"}, {"cleared ILS Z runway 28 left approach", "app ILS Z 28l"},
        {"cleared rnav z 28l approach", "app rnav z 28l"}, {"cleared for the approach", "app"}, {"cleared visual approach runway 28R", "visual 28R"},
        {"turn left heading 250, maintain 3000 until established on the localizer, cleared ILS runway 28L approach", "ptac l 250 3000 ILS 28L"},
        {"4 miles from GERPA, turn left heading 250, maintain 3000 until established, cleared ILS runway 28L approach", "ptac l 250 3000 ILS 28L"},
        {"turn left heading 250, cleared ILS runway 28L approach", "ptac l 250 ILS 28L"},
        {"expect ILS runway 28L", "expect ILS 28L"}, {"expect vectors for the ILS runway 28L approach", "expect ILS 28L vectors"}, {"expect visual approach runway 28R", "expect visual 28R"},
        {"cancel approach clearance", "capp"}, {"break off the approach", "capp"}, {"execute missed approach", "missed"},
        {"go around", "ga"}, {"go around, fly runway heading, climb and maintain 3000", "ga rh 3000"}, {"go around, turn left heading 180, climb and maintain 4000", "ga l 180 4000"},
        {"return to the field", "return"}, {"return to the airport", "return"}, {"clear the flight plan", "return"}, {"return to the airport, expect ILS 28L", "return ILS 28L"},
        {"line up and wait", "pos"}, {"runway 28L, line up and wait", "pos runway 28L"}, {"luaw", "pos"}, {"cleared for takeoff runway 27", "cto runway 27"},
        {"runway 28L, cleared for takeoff", "cto runway 28L"}, {"cleared for take off", "cto"}, {"cleared for takeoff, turn right heading 300", "cto r 300"},
        {"fly runway heading, runway 28L, cleared for takeoff", "cto rh runway 28L"}, {"make right closed traffic, runway 28R, cleared for takeoff", "ctomrt runway 28R"},
        {"cancel takeoff clearance", "ctoc"}, {"cleared to land", "cl"}, {"runway 28L, cleared to land", "cl 28L"}, {"number two, cleared to land", "cl"},
        {"cleared touch and go", "tg"}, {"cleared stop and go", "sg"}, {"cleared low approach", "la"}, {"make full stop", "fs"},
        {"make left traffic", "mlt"}, {"enter left downwind runway 28L", "eld 28L"}, {"extend your downwind", "ext downwind"}, {"turn base", "tb"}, {"make short approach", "msa"},
        {"make a left 360", "ml3"}, {"make right 360", "mr3"}, {"left 360 turn", "ml3"}, {"turn right at C", "exit C r"}, {"exit at C", "exit C"},
        {"cross runway 27", "cross 27"}, {"hold short of runway 28L", "hold short of 28L"}, {"hold position", "hold"}, {"hold short", "hold short"},
        {"runway 28L, taxi via A, B, hold short of runway 34", "taxi A B 28L hs 34"}, {"taxi to runway 28L via A B", "taxi A B 28L"}, {"pushback approved, face west", "push 270"},
        {"hold short of taxiway B", "hold short of B"}, {"hold short of runway 28L at B", "hold short of 28L"}, {"short of 34", "hs 34"}, {"continue", "res"},
        {"runway 28L, taxi via B F1", "taxi B F1 28L"}, {"taxi runway 28L via B", "taxi B 28L"}, {"taxi via 28L B", "taxi via 28L B"},
        {"give way to EIN123", "giveway EIN123"}, {"give way to the EIN123", "giveway EIN123"}, {"yield to 123", "giveway 123"}, {"follow EIN123", "follow EIN123"},
        {"give way to EIN123, taxi via B", "giveway EIN123 taxi B"}, {"after EIN123, taxi via B", "giveway EIN123 taxi B"},
        {"after EIN123 has passed, runway 28L, taxi via B", "giveway EIN123 taxi B 28L"}, {"give way to EIN123, pushback approved, face west", "giveway EIN123 push 270"},
        {"give way to EIN123, then taxi b 28l", "giveway EIN123 taxi b 28l"},
        {"squawk 4301", "sq 4301"}, {"squawk 4301 and ident", "sqi 4301"}, {"squawk vfr", "sq 1200"}, {"ident", "id"},
        {"contact tower 118.6", "contact tower 118.6"}, {"monitor ground 121.9", "contact ground 121.9"},
        {"at lumix, descend and maintain 5000", "at lumix, cm 5000 descend"}, {"passing 5000, turn left heading 270", "at 5000 tl 270"}, {"in 30 fly heading 270", "in 30 fh 270"},
    };
    T_CASE("spoken: approaches, the runway, the ground");
    ALL(v);
}

static void test_together(void)
{
    static const said v[] = {
        {"turn left heading 200, descend and maintain 4000", "tl 200 | cm 4000 descend"},
        {"turn left heading 200 and descend and maintain 4000 please", "tl 200 | cm 4000 descend"},
        {"uh, please turn left heading 200, then descend and maintain 4000", "tl 200 | cm 4000 descend"},
        {"radar contact, climb and maintain 5000", "cm 5000 climb"}, {"roger", ""}, {"wind 270 at 10, runway 28L cleared to land", "cl 28L"},
        /* told to a pilot it is news; typed by itself it is the command */
        {"wind 270/10, cleared to land 28L", "cl 28L"}, {"wind 270 at 10", ""}, {"wind 270/15g25", "wind 270/15g25"}, {"wind calm", "wind calm"},
        {"wind 3000 270/20", "wind 3000 270/20"}, {"wind real", "wind real"},
        {"contact ground 121.9 and turn left heading 270", "contact ground 121.9 | tl 270"},
        {"cleared direct lumix, climb and maintain 5000, reduce speed to 210", "dct lumix | cm 5000 climb | spd 210"},
        {"maintain 180 knots until 5 mile final, cleared ILS 28L approach", "spd 180 until 5 | app ILS 28L"},
        {"runway 28L, cleared to land, hold short of runway 34", "cl 28L | hold short of 34"},
        {"cross runway 16, hold short of runway 28L", "cross 16 | hold short of 28L"}, {"exit c, hold short of 28r", "exit c | hold short of 28r"},
        {"runway 28L, taxi via A, cross runway 34, hold short of taxiway B", "taxi A 28L | cross 34 | hold short of B"},
        {"taxi b 28l, give way to EIN123", "taxi b 28l | giveway EIN123"}, {"taxi a, b, 28l", "taxi a, b, 28l"},
        {"behind EIN123, taxi via b, contact ground 121.9", "giveway EIN123 taxi b | contact ground 121.9"},
        {"spd 210, cleared ILS 28L approach", "spd 210 | app ILS 28L"}, {"fh 250, descend and maintain 4000", "fh 250 | cm 4000 descend"}, {"fh 250; climb and maintain 5000", "fh 250 | cm 5000 climb"},
        {"TURN LEFT HEADING 200", "tl 200"}, {"  turn   left  heading 200 , ", "tl 200"},
        /* what is typed stays as it is */
        {"fh 250", "fh 250"}, {"cm 5000; spd 210", "cm 5000 | spd 210"}, {"taxi a b 28l", "taxi a b 28l"}, {"say again", "say again"}, {"resume exam 3", "resume exam 3"},
        {"say turn left heading 200, climb and maintain 5000", "say turn left heading 200, climb and maintain 5000"}, {"remarks cleared to land", "remarks cleared to land"},
        {"rte lumix dct dub", "rte lumix dct dub"}, {"cross 28r", "cross 28r"}, {"hold", "hold"}, {"at lumix cm 5000", "at lumix cm 5000"}, {"exp fl120", "exp fl120"},
        {"behind ein123 taxi b 28l", "giveway ein123 taxi b 28l"}, {"hs 16", "hs 16"}, {"hs", "hs"}, {"giveway ein123", "giveway ein123"}, {"giveway ein123 ", "giveway ein123"}, {"follow ein123 h", "follow ein123 h"}, {"after lumix cm 5000", "after lumix cm 5000"},
    };
    /* two things that it can mean, or a part that nobody knows: none of it */
    static const said ask[] = {
        {"turn left 20", "?"}, {"turn left 360", "?"}, {"right 360", "?"}, {"maintain 250", "?"}, {"cleared for the option", "?"}, {"turn left heading 200 direct lumix", "?"},
        {"turn left heading 200, turn right heading 300", "?"}, {"climb and maintain 5000, descend and maintain 4000", "?"},
        {"turn left heading 200 and dance", "?"}, {"at lumix, fly heading 270 and descend and maintain 5000", "?"},
    };
    static const char *const typed[] = {"hold short 27", "hold short of 27", "cross runway 27", "contact the tower 118.6", "cto 270", "resume normal speed"};
    size_t i;
    T_CASE("spoken: several in one breath, and words that do not matter");
    ALL(v);
    T_CASE("spoken: a question, and never a guess");
    ALL(ask);
    T_CASE("every example of a command is that command still");
    for (i = 0; i < sbx_cmd_count(); i++) {
        const sbx_cmd *c = sbx_cmd_at(i);
        char one[SBX_LINE_MAX + 1];
        const char *more = sbx_cmd_split(c->example, one, sizeof one);
        t_checks++;
        if (more != NULL || sbx_cmd_read(one, 1, NULL) != c || sbx_cmd_read(c->example, 0, NULL) != c)
            t_fail(__FILE__, __LINE__, "\"%s\" is not %s any more, but \"%s\"", c->example, c->name, one);
    }
    T_CASE("what is typed as a command stays as it is typed: files keep it");
    for (i = 0; i < sizeof typed / sizeof typed[0]; i++) {
        char one[SBX_LINE_MAX + 1];
        T_ASSERT(sbx_cmd_split(typed[i], one, sizeof one) == NULL);
        T_EQ_STR(one, typed[i]);
    }
}

/* What only tells something ends where it is said, and nothing that follows it is lost: it is read, or the whole line is refused. */
static void test_news(void)
{
    static const said v[] = {
        {"radar contact 5 miles west of the airport, climb and maintain 5000", "cm 5000 climb"}, {"radar contact. Climb and maintain 5000", "cm 5000 climb"},
        {"radar contact 5 miles east of LUMIX, turn left heading 250, descend and maintain 4000", "tl 250 | cm 4000 descend"}, {"cross LUMIX at 9000, cm 5000", "cfix LUMIX 9000 | cm 5000"}, {"radar contact 4000", "?"},
        {"altimeter 29.92, descend and maintain 4000", "cm 4000 descend"}, {"altimeter two niner niner two, descend and maintain 4000", "cm 4000 descend"},
        {"altimeter 2992 descend and maintain 4000", "cm 4000 descend"}, {"qnh 1013 climb and maintain 5000", "cm 5000 climb"},
        {"turn right heading 300 for spacing", "tr 300"}, {"turn right heading 300 for traffic, descend and maintain 4000", "tr 300 | cm 4000 descend"},
        {"turn right heading 300 to join the runway 28L localizer", "tr 300 | loc 28L"},
        {"turn left heading 250 until established, cleared ILS runway 28L approach", "ptac l 250 ILS 28L"},
        {"contact tower climb and maintain 5000", "contact tower | cm 5000 climb"}, {"contact approach 125.35 when leaving 4000", "?"},
        {"traffic no factor, climb and maintain 5000", "cm 5000 climb"}, {"traffic 2 o'clock 5 miles, turn left heading 180", "?"},
        {"radar contact, turn quickly somewhere", "?"},
    };
    T_CASE("spoken: news end at their clause, and what follows counts");
    ALL(v);
}

/* One place after another, differences and speeds, sides. */
static void test_meant(void)
{
    static const said numbers[] = {
        {"heading two fifty", "fh 250"}, {"turn left heading one eighty five", "tl 185"}, {"heading two hundred fifty", "fh 250"},
        {"descend and maintain twelve thousand", "cm 12000 descend"}, {"climb and maintain flight level two forty", "cm fl240 climb"},
        {"turn left heading 250 degrees", "tl 250"}, {"climb and maintain 350 feet", "cm 350 feet climb"},
    };
    static const said fixes[] = {
        {"direct LUMIX, then direct BANOR", "dct LUMIX BANOR"}, {"direct LUMIX then direct BANOR", "dct LUMIX BANOR"}, {"direct LUMIX, direct BANOR", "dct LUMIX BANOR"},
        {"dct LUMIX, dct BANOR", "dct LUMIX BANOR"}, {"proceed direct LUMIX, then proceed direct BANOR", "dct LUMIX BANOR"},
        {"cleared direct LUMIX, direct BANOR, direct GERPA", "dct LUMIX BANOR GERPA"}, {"then direct BANOR", "then BANOR"},
        {"direct LUMIX, then fly heading 090", "depart LUMIX 090"}, {"direct LUMIX, then turn left heading 090", "?"}, {"direct LUMIX, fly heading 090", "?"},
        {"cross 5 miles north of LUMIX at 5000", "?"},
    };
    static const said speeds[] = {
        {"slow 60", "spd 60"}, {"slow down 60", "spd 60"}, {"slow to 60", "spd 60"}, {"reduce speed 60", "spd 60"}, {"increase speed 60", "spd 60"},
        {"slow by 20", "spd -20"}, {"20 knots slower", "spd -20"}, {"fly 20 knots slower", "spd -20"}, {"20 knots faster", "spd +20"}, {"reduce speed by 60", "spd -60"},
    };
    static const said others[] = {
        {"go around, turn right heading 180", "ga r 180"}, {"go around, fly heading 180, climb and maintain 4000", "ga 180 4000"}, {"make a left 270", "m2 l"},
        {"make right 270", "m2 r"}, {"cancel landing clearance", "cl off"}, {"landing clearance cancelled", "cl off"}, {"tl 270 and cm 4000", "tl 270 | cm 4000"},
        {"rte lumix and then dct banor", "rte lumix | then banor"},
    };
    T_CASE("spoken: numbers in words");
    ALL(numbers);
    T_CASE("spoken: one fix after another, and what comes after a fix is never done at once");
    ALL(fixes);
    T_CASE("spoken: a speed, or so much slower");
    ALL(speeds);
    T_CASE("spoken: the side of a turn is kept, and what takes a clearance back");
    ALL(others);
}

/* What docs/sweatbox-commands.md shows as said, in quotes, is understood. */
static void test_page(void)
{
    static char doc[90000];
    FILE *f = fopen("docs/sweatbox-commands.md", "rb");
    char one[SBX_LINE_MAX + 1], got[900];
    const char *p, *q, *end;
    size_t n = f != NULL ? fread(doc, 1, sizeof doc - 1u, f) : 0;
    int found = 0;
    T_CASE("spoken: every phrase on the page about the commands");
    if (f != NULL)
        fclose(f);
    T_ASSERT(n > 0 && n < sizeof doc - 1u);
    doc[n] = '\0';
    p = strstr(doc, "| Said |");
    T_ASSERT(p != NULL && (end = strstr(p, "\n- ")) != NULL);
    while ((p = strchr(p, '"')) != NULL && p < end) {
        q = strchr(++p, '"');
        T_ASSERT(q != NULL && q < end && (size_t)(q - p) < sizeof one);
        text_snprintf(one, sizeof one, "%.*s", (int)(q - p), p);
        apart(one, got, sizeof got);
        t_checks++;
        found++;
        if (got[0] == '\0' || strchr(got, '?') != NULL)
            t_fail(__FILE__, __LINE__, "\"%s\" is \"%s\"", one, got);
        p = q + 1;
    }
    T_ASSERT(found > 50);
}

/* Any words of controllers in any order: it never ends in a wrong place, and what comes out is a command or nothing. */
static void test_any(void)
{
    static const char *const w[] = {"turn", "left", "right", "heading", "250", "20", "degrees", "climb", "and", "maintain", "5000", "descend", "via", "the", "cleared", "ILS",
                                    "runway", "28L", "approach", "to", "land", "for", "takeoff", "speed", "your", "discretion", ",", "until", "established", "direct", "LUMIX",
                                    "hold", "short", "of", "at", "in", "expect", "vectors", "contact", "118.6", "one", "zero", "thousand", "go", "around", "resume", "normal", ";"};
    static const char *const ground[] = {"give", "way", "to", "giveway", "gw", "yield", "behind", "follow", "after", "EIN123", "the", "has", "passed", "and", "then", ",",
                                         "taxi", "via", "b", "push", "pushback", "approved", "hold", "short", "of", "runway", "28L", "h", "t", ";"};
    uint32_t r = 2026;
    char line[SBX_LINE_MAX + 1], got[4000];
    int i, k;
    T_CASE("spoken: any words in any order");
    for (i = 0; i < 4000; i++) {
        size_t n = 0;
        for (k = 0; k < 3 + i % 30; k++) {
            r = r * 1103515245u + 12345u;
            n += (size_t)text_snprintf(line + n, sizeof line - n, "%s%s", k > 0 ? " " : "", w[(r >> 16) % (sizeof w / sizeof w[0])]);
            if (n > sizeof line - 20u)
                break;
        }
        apart(line, got, sizeof got);
        t_checks++;
    }
    for (i = 0; i < 6000; i++) { /* one goes first, and all that is said about it: the line ends where its memory does */
        size_t n = 0;
        char *z;
        for (k = 0; k < 1 + i % 9; k++) {
            r = r * 1103515245u + 12345u;
            n += (size_t)text_snprintf(line + n, sizeof line - n, "%s%s", k > 0 ? " " : "", ground[(r >> 16) % (sizeof ground / sizeof ground[0])]);
        }
        z = malloc(n + 1u);
        T_ASSERT(z != NULL);
        if (z == NULL)
            return;
        memcpy(z, line, n + 1u);
        apart(z, got, sizeof got);
        free(z);
        t_checks++;
    }
}

/* ---- and flown ---------------------------------------------------------------------------------- */

static double mag(double t) { return sbx_norm360(t + 3.0); }

static void test_speed(void)
{
    sbx_sim *s = world(1);
    uint32_t id = play_add(s, "i l j LUMI2R.LUMIX B738");
    ac *c;
    T_CASE("resume normal speed keeps the published ones, delete speed restrictions does not");
    OK(id, "spd 230");
    OK(id, "resume normal speed");
    c = sim_get(s, id);
    T_ASSERT(c->hold_kt == 0.0 && !c->fms.no_limits);
    OK(id, "spd 230");
    OK(id, "delete speed restrictions");
    c = sim_get(s, id);
    T_ASSERT(c->hold_kt == 0.0 && c->fms.no_limits);
    OK(id, "comply with speed restrictions");
    T_ASSERT(!sim_get(s, id)->fms.no_limits);
    T_CASE("20 knots more, or less");
    OK(id, "spd 230");
    OK(id, "spd +20");
    T_ASSERT(sim_get(s, id)->hold_kt == 250.0);
    OK(id, "reduce speed 40 knots");
    T_ASSERT(sim_get(s, id)->hold_kt == 210.0);
    OK(id, "spd 220+");
    T_EQ_INT(sim_get(s, id)->fms.spd_kind, FSPD_LEAST);
    OK(id, "maintain present speed");
    T_ASSERT(fabs(sim_get(s, id)->hold_kt - play_at(s, id)->ias_kt) < 3.0);
    T_CASE("an approach clearance ends the speed that was given before, not the one that comes with it");
    sbx_sim_next_line(s);
    OK(id, "app 28l");
    T_ASSERT(sim_get(s, id)->hold_kt == 0.0);
    T_ASSERT(strstr(play_answer, TE(sweatbox_navcmd_speed_over)) != NULL);
    sbx_sim_next_line(s);
    OK(id, "spd 210");
    OK(id, "app 28l");
    T_ASSERT(sim_get(s, id)->hold_kt == 210.0);
    sbx_sim_next_line(s);
    OK(id, "app 28l");
    T_ASSERT(sim_get(s, id)->hold_kt == 0.0);
    OK(id, "spd 180 until 5 mile final");
    sbx_sim_next_line(s);
    OK(id, "app 28l");
    T_ASSERT(sim_get(s, id)->hold_kt == 180.0);
    sbx_sim_delete_all(s);
    T_CASE("and so does the clearance to descend via the arrival");
    id = play_add(s, "i l j LUMI2R.LUMIX B738");
    OK(id, "spd 230");
    play_run(s, 1.0);
    OK(id, "dvia");
    T_ASSERT(sim_get(s, id)->hold_kt == 0.0);
    OK(id, "descend via the LUMI2 arrival");
    NO(id, "descend via the BANO2K arrival", TE(sweatbox_navcmd_other_star));
    OK(id, "resume the LUMI2R arrival");
    NO(id, "climb via the LUMI1A departure", TE(sweatbox_navcmd_not_its_sid));
    sbx_sim_free(s);
}

static void test_exp(void)
{
    sbx_sim *s = world(2);
    uint32_t id = play_add(s, "i l j -90 30 4000 B738");
    T_CASE("expedite through 6000: and on to what it was given");
    OK(id, "cm 10000");
    OK(id, "expedite through 6000");
    T_ASSERT(sim_get(s, id)->hold_alt == 10000.0);
    play_run(s, 400.0);
    T_ASSERT(fabs(play_at(s, id)->alt_ft - 10000.0) < 60.0);
    NO(id, "expedite through 11000", TE(sweatbox_navcmd_exp_not_through));
    OK(id, "expedite descent to 6000");
    T_ASSERT(sim_get(s, id)->hold_alt == 6000.0);
    sbx_sim_free(s);
}

static void test_says(void)
{
    sbx_sim *s = world(3);
    uint32_t id = play_add(s, "i l j -90 30 4000 B738");
#define ANSWERS(line, want)                                                                                     \
    do {                                                                                                        \
        play_heard[0] = '\0';                                                                                   \
        OK(id, line);                                                                                           \
        t_checks++;                                                                                             \
        if (!play_was_heard(want))                                                                              \
            t_fail(__FILE__, __LINE__, "\"%s\": it said \"%s\", want \"%s\"", (line), play_heard, (want));      \
    } while (0)
    T_CASE("say altitude: the pilot answers with the value");
    OK(id, "say 118.6 hello");
    ANSWERS("say altitude", play_text(TE(sweatbox_pilot_altitude), 4000));
    ANSWERS("say heading", TE(sweatbox_pilot_heading));
    ANSWERS("say airspeed", TE(sweatbox_pilot_speed));
    OK(id, "cm 6000");
    ANSWERS("say altitude", play_text(TE(sweatbox_pilot_altitude_to), 4000, 6000));
    OK(id, "app 28l");
    ANSWERS("say intentions", play_text(TE(sweatbox_pilot_to_land), "28L"));
    ANSWERS("say altitude is good here", "altitude is good here");
    T_CASE("contact: who the pilot talks to, and say uses the frequency");
    OK(id, "contact Tower 118.6");
    T_EQ_STR(play_at(s, id)->contact, "TOWER 118.6");
    T_EQ_INT((int)play_at(s, id)->contact_khz, 118600);
    ANSWERS("say hello", "hello");
    T_EQ_INT((int)play_khz, 118600);
    OK(id, "contact departure");
    T_EQ_INT((int)play_at(s, id)->contact_khz, 0);
    OK(id, "monitor ground 121.905");
    T_EQ_INT((int)play_at(s, id)->contact_khz, 121905);
    NO(id, "contact", TE(sweatbox_refused_contact));
    sbx_sim_free(s);
}

static void test_landing(void)
{
    sbx_sim *s = world(4);
    uint32_t id = play_add(s, "i l j 28r 6");
    T_CASE("cleared to land: seen in the list, until it goes around");
    NO(id, "cleared to land runway 28L", play_text(TE(sweatbox_refused_other_runway), "28R", "28L"));
    T_EQ_INT(play_at(s, id)->cleared_land, 0);
    OK(id, "runway 28R, cleared to land");
    T_EQ_INT(play_at(s, id)->cleared_land, 1);
    T_ASSERT(strstr(play_at(s, id)->status, TE(sweatbox_remark_cleared_land)) != NULL);
    play_run(s, 60.0);
    T_EQ_INT(play_at(s, id)->cleared_land, 1);
    OK(id, "go around");
    T_EQ_INT(play_at(s, id)->cleared_land, 0);
    play_run(s, 5.0);
    T_EQ_INT(play_at(s, id)->cleared_land, 0);
    T_ASSERT(strstr(play_at(s, id)->status, TE(sweatbox_remark_cleared_land)) == NULL);
    sbx_sim_delete_all(s);
    id = play_add(s, "v s p 28r 3");
    OK(id, "mlt");
    OK(id, "cl");
    OK(id, "ga");
    UNTIL(id, SBX_ST_FINAL, 900);
    T_EQ_INT(play_at(s, id)->cleared_land, 0); /* back on final after a round: it needs another one */
    sbx_sim_delete_all(s);
    id = play_add(s, "i l j LUMI2R.LUMIX B738");
    NO(id, "cleared to land", TE(sweatbox_refused_not_arriving));
    OK(id, "app 28l");
    OK(id, "cl 28l");
    T_EQ_INT(play_at(s, id)->cleared_land, 1);
    T_CASE("another approach clearance: not to land any more. And it lands without");
    OK(id, "app 28r");
    T_EQ_INT(play_at(s, id)->cleared_land, 0);
    sbx_sim_delete_all(s);
    id = play_add(s, "v s p 10r 3");
    T_CASE("cleared to land, hold short of: that runway");
    OK(id, "hold short of runway 34");
    T_ASSERT(sim_get(s, id)->lahso >= 0);
    UNTIL(id, SBX_ST_LANDING, 300);
    sbx_sim_free(s);
}

static uint32_t lined_up(sbx_sim *s, const char *rw)
{
    uint32_t id = play_add(s, "i l j -90 18 8000 B738");
    ac *c = sim_get(s, id);
    rwview v;
    T_ASSERT(c != NULL && rw_find(&s->f->g, rw, &v) == 0);
    c->nav = NAV_HEADING;
    c->pub.on_ground = 1;
    ac_place(s, c, sbx_from_xy(&s->f->g.pl, rw_at(&v, v.thr + 50.0, 0.0)), sim_field(s), v.course, 0);
    c->surf = c->rw_surf = v.surf;
    c->rw_end = v.end;
    c->pub.st = SBX_ST_POSITION;
    c->hold_alt = 0;
    ac_refresh(s, c);
    return id;
}

static void test_departure(void)
{
    sbx_sim *s = world(5);
    uint32_t id = lined_up(s, "28L");
    int i, wrong = 0;
    T_CASE("cleared for take-off on another runway than its own: no");
    NO(id, "runway 28R, cleared for takeoff", play_text(TE(sweatbox_refused_other_runway), "28L", "28R"));
    T_ASSERT(!play_at(s, id)->cleared_takeoff);
    T_CASE("cleared for take-off, turn right heading 180: the way round that was said");
    OK(id, "runway 28L, cleared for takeoff, turn right heading 180");
    for (i = 0; i < 5 * 240; i++) {
        play_step(s);
        wrong |= mag(play_at(s, id)->hdg) > 190.0 && mag(play_at(s, id)->hdg) < 270.0; /* over north, not over south */
    }
    T_ASSERT(fabs(sbx_angle(mag(play_at(s, id)->hdg), 180.0)) < 3.0);
    T_ASSERT(!wrong);
    T_CASE("fly runway heading, long after the take-off");
    OK(id, "fly runway heading");
    play_run(s, 150.0);
    T_ASSERT(fabs(sbx_angle(mag(play_at(s, id)->hdg), 278.0)) < 3.0);
    sbx_sim_delete_all(s);
    id = play_add(s, "i l j -90 30 4000 B738");
    NO(id, "fly runway heading", TE(sweatbox_refused_no_runway_heading));
    T_CASE("a heading and an approach in one breath, without an altitude");
    OK(id, "turn left heading 255, cleared ILS runway 28L approach");
    T_ASSERT(sim_get(s, id)->hold_alt == 4000.0 && sim_get(s, id)->fms.cleared == 1);
    OK(id, "ptac 250 3000 ils28l");
    T_ASSERT(sim_get(s, id)->hold_alt == 3000.0);
    sbx_sim_free(s);
}

void suite_sbx_phrase(void)
{
    test_flying();
    test_clearance();
    test_airport();
    test_together();
    test_news();
    test_meant();
    test_page();
    test_any();
    test_speed();
    test_exp();
    test_says();
    test_landing();
    test_departure();
}
