/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Every command of the sweatbox by every one of its names: what it does, and
 * what is said when it cannot be done. The last test looks whether one was
 * forgotten. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sbx_play.h"
#include "suites.h"

/* Done, and the line it answers with. */
#define SAYS(id, line, what)                                                              \
    do {                                                                                  \
        OK(id, line);                                                                     \
        t_checks++;                                                                       \
        if (strstr(play_said, (what)) == NULL)                                            \
            t_fail(__FILE__, __LINE__, "\"%s\": \"%s\", want \"%s\"", (line), play_said, (what)); \
    } while (0)
#define NEAR(got, want, within)                                                                  \
    do {                                                                                         \
        double g_ = (got), w_ = (want);                                                          \
        t_checks++;                                                                              \
        if (!(fabs(g_ - w_) <= (within)))                                                        \
            t_fail(__FILE__, __LINE__, "%s is %g, want %g within %g", #got, g_, w_, (double)(within)); \
    } while (0)

static double mag(const sbx_sim *s, uint32_t id) { return to_mag(s, play_at(s, id)->hdg); }

/* Headings: 360 and 0 are the same. */
static double off(double a, double b) { return fabs(sbx_angle(a, b)); }

/* ---- adding ------------------------------------------------------------------ */

static void test_adding(void)
{
    sbx_sim *s = play_start(11);
    uint32_t id;
    T_CASE("add: its three forms, and what is wrong with others");
    id = play_add(s, "v s p @GA2");
    T_ASSERT(strncmp(play_said, "Aircraft added: ", 16) == 0);
    T_EQ_STR(play_at(s, id)->status, "Parked at GA2");
    T_ASSERT(play_at(s, id)->on_ground && play_at(s, id)->rules == 'V');
    id = play_add(s, "i h j 28r 15");
    T_EQ_INT(play_at(s, id)->st, SBX_ST_FINAL);
    NEAR(play_at(s, id)->alt_ft, 242.0 + 15.0 * 318.0, 150.0);
    id = play_add(s, "v s p -270 10 2500 PA28");
    T_EQ_STR(play_at(s, id)->type, "PA28");
    T_EQ_INT(play_at(s, id)->st, SBX_ST_FLYING);
    NEAR(play_at(s, id)->alt_ft, 2500.0, 0.5);
    T_ASSERT(off(mag(s, id), 90.0) < 1.0); /* towards the airport */
    id = play_add(s, "v s h -90 5 1500 r44");
    T_EQ_STR(play_at(s, id)->type, "R44");
    NO(0, "add", "Missing parameters. Example: \"add i h j 4r 15\"");
    NO(0, "add i h j", "Missing parameters.");
    NO(0, "add v s p -270 10 2500 c172 c152", "too many parameters");
    NO(0, "add x s p @GA1", "Invalid flight rules. Must be V or I.");
    NO(0, "add v x p @GA1", "Invalid weight class. Must be S, M, L or H.");
    NO(0, "add v s x @GA1", "Invalid engine type. Must be P, T, J or H.");
    NO(0, "add v h p @GA1", "Invalid combination of weight class and engine type.");
    NO(0, "add v s p @GA99", "Parking space GA99 not found in airport file.");
    NO(0, "add v s p @GA2", "Parking space GA2 is taken by ");
    NO(0, "add v s p 99", "4th parameter must be a parking space");
    NO(0, "add v s p 99 5", "Runway not found in airport file.");
    NO(0, "add v s p 28r 0", "Invalid distance. Must be between 1 and 500.");
    NO(0, "add v s p 28r 501", "Invalid distance.");
    NO(0, "add v s p -270 10", "Must be at least 6 parameters");
    NO(0, "add v s p -400 10 2500", "Invalid radial.");
    NO(0, "add v s p -270 x 2500", "Invalid distance.");
    NO(0, "add v s p -270 10 x", "Invalid altitude.");
    NO(0, "add v s p -270 10 100", "Specified altitude is below field elevation.");

    T_CASE("arrivals, departures");
    sbx_sim_delete_all(s);
    SAYS(0, "arrivals 28r 4 6 jt", "4 arrivals for 28R, ");
    T_EQ_INT(sbx_sim_count(s), 4);
    NO(0, "arrivals", "Which runway, and how many?");
    NO(0, "arrivals 99 4", "Runway not found in airport file.");
    NO(0, "arrivals 28r 51", "How many? 1 to 50.");
    NO(0, "arrivals 28r 4 1", "Miles between them are 2 to 50");
    NO(0, "arrivals 28r 4 xyz", "the mix is of the letters j, t, p and h");
    sbx_sim_delete_all(s);
    SAYS(0, "departures 3 jpt", "3 aircraft: ");
    T_EQ_INT(sbx_sim_count(s), 3);
    NO(0, "departures", "How many? 1 to 50.");
    NO(0, "departures 3 q", "The mix is of the letters");
    play_run(s, 5);
    sbx_sim_free(s);
}

/* ---- on the ground ------------------------------------------------------------- */

static void test_ground(void)
{
    sbx_sim *s = play_start(12);
    uint32_t id = play_add(s, "v s p @GA1 C172"), b;
    char line[500];
    int i;
    T_CASE("parked, it can only taxi");
    NO(id, "hold", "Not taxiing.");
    NO(id, "res", "Not holding.");
    NO(id, "cross", "Cross what?");
    NO(id, "cross zz", "Runway/taxiway not found in airport file.");
    NO(id, "cross 16", "Not holding short of that runway/taxiway, and not planning to.");
    NO(id, "nostop", "Not landed or on final.");
    NO(id, "pass", "Not taxiing.");
    NO(id, "pos", "Not taxiing or holding short.");
    NO(id, "hs", "Not commanded to position and hold or cleared for takeoff.");
    NO(id, "cto", "Not taxiing, holding short or in position.");
    NO(id, "ctomlt", "Not taxiing, holding short or in position.");
    NO(id, "ctomrt", "Not taxiing, holding short or in position.");
    NO(id, "ctoc", "Not cleared for takeoff.");
    NO(id, "ctopp", "Not a helo.");

    T_CASE("taxi routes that are none");
    NO(id, "taxi", "Must specify at least one taxiway, runway or parking space to taxi to.");
    NO(id, "taxi zz 28l", "Taxiway ZZ not defined in airport file.");
    NO(id, "taxi m 99", "99");
    NO(id, "taxi g1 @nope", "Parking space NOPE not defined in airport file.");
    NO(id, "taxi m b7 28l", "M and B7 do not intersect.");
    NO(id, "taxi g1 @GA2 m", "Only the last step can be a parking space.");
    NO(id, "taxi g1 g1 m", "G1 occurs twice in a row in the taxi route.");
    NO(id, "taxi g1 m hs @GA2", "Can't hold short of a parking space.");
    copy_str(line, sizeof line, "taxi");
    for (i = 0; i < 101; i++)
        snprintf(line + strlen(line), sizeof line - strlen(line), i % 2 ? " m" : " f");
    NO(id, line, "Too many taxi steps. Maximum of 100.");
    NO(id, "taxi g1 m hs a b b2 b4 b7 f f1 k n n1 n4", "Too many hold points. Maximum of 10 including the destination runway.");

    T_CASE("hold, res, cross");
    OK(id, "taxi g1 m f b b7 28l hs f");
    T_ASSERT(strstr(play_at(s, id)->todo, "28L") != NULL);
    play_run(s, 40);
    T_ASSERT(play_at(s, id)->gs_kt > 5.0);
    OK(id, "hold");
    play_run(s, 15);
    T_ASSERT(play_at(s, id)->gs_kt < 0.01);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_HOLD);
    NO(id, "hold", "Not taxiing.");
    NO(id, "pass", "Nobody is in the way.");
    OK(id, "res");
    play_run(s, 10);
    T_ASSERT(play_at(s, id)->gs_kt > 2.0);
    NO(id, "res", "Not holding.");
    OK(id, "stop");
    play_run(s, 10);
    OK(id, "res");
    UNTIL(id, SBX_ST_HOLD_SHORT, 400);
    T_EQ_STR(play_at(s, id)->hold_short, "F");
    OK(id, "cross f");
    NO(id, "cross f", "Not holding short of that runway/taxiway, and not planning to.");
    NO(id, "cross 28l", "Can't resume taxi while holding short of departure runway, use the \"pos\" command.");
    OK(id, "taxi f b b7 28l hs b7"); /* on the way, another way */
    OK(id, "cross b7");              /* before it is there */
    NO(id, "cross b7", "not planning to.");
    NO(id, "ctopp", "Not a helo.");

    T_CASE("pos, hs, cto, ctoc and their other names, before it is there");
    OK(id, "pos");
    OK(id, "hs");
    NO(id, "hs", "Not commanded to position and hold");
    OK(id, "ph");
    OK(id, "cto 140");
    OK(id, "pos"); /* takes the clearance back, but lines up */
    NO(id, "ctoc", "Not cleared for takeoff.");
    OK(id, "ctomrt");
    OK(id, "cancel");
    OK(id, "ctomlt");
    OK(id, "can");
    UNTIL(id, SBX_ST_HOLD_SHORT, 600);
    T_EQ_STR(play_at(s, id)->hold_short, "28L");
    NO(id, "res", "use the \"pos\" command.");
    OK(id, "pos");
    UNTIL(id, SBX_ST_POSITION, 60);
    play_run(s, 60);
    NO(id, "pos", "Not taxiing or holding short.");
    NO(id, "hs", "Not commanded to position and hold");
    OK(id, "cto");
    NO(id, "hs", "Already past the hold line.");
    OK(id, "ctoc");
    OK(id, "cto");
    UNTIL(id, SBX_ST_TAKEOFF, 10);
    play_run(s, 4);
    NO(id, "taxi b", "Not taxiing, parked, holding short, holding in position, or landed.");
    NO(id, "cto", "Not taxiing, holding short or in position.");
    OK(id, "ctoc"); /* gives up */
    play_run(s, 30);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_POSITION);
    T_ASSERT(strstr(play_heard, "Stopped on runway 28L.") != NULL && play_at(s, id)->gs_kt < 0.01);
    SAYS(id, "cto 999", "Invalid heading, using runway heading.");
    UNTIL(id, SBX_ST_TAKEOFF, 10);
    while (play_at(s, id)->gs_kt < 50.0 && play_at(s, id)->st == SBX_ST_TAKEOFF)
        play_step(s);
    NO(id, "ctoc", "Too fast to stop.");
    UNTIL(id, SBX_ST_DEPARTING, 30);
    play_run(s, 60);
    T_ASSERT(off(mag(s, id), to_mag(s, xy_bearing(s->g.rw[1].b, s->g.rw[1].a))) < 1.0);
    NO(id, "taxi b", "Not taxiing, parked,");
    NO(id, "res", "Not holding.");
    sbx_sim_delete_all(s);

    T_CASE("behind another one: it waits, or passes");
    sbx_check_init(&play_check);
    b = play_add(s, "v s p @GA2 C152");
    id = play_add(s, "v s p @GA1 C172");
    OK(b, "taxi g1 m f b b7 28l");
    play_run(s, 45);
    OK(b, "hold");
    OK(id, "taxi g1 m f b b7 28l");
    UNTIL(id, SBX_ST_FOLLOW, 200);
    play_run(s, 20);
    T_ASSERT(play_at(s, id)->gs_kt < 0.01);
    T_ASSERT(sbx_dist_ft(play_at(s, id)->pos, play_at(s, b)->pos) > 40.0);
    NO(id, "res", "goes on by itself. Use \"pass\" to taxi past.");
    play_run(s, 100);
    T_ASSERT(strstr(play_heard, "who is not moving.") != NULL);
    OK(id, "pass");
    play_run(s, 60);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_TAXI);
    OK(b, "res"); /* now that one is behind */
    play_run(s, 60);
    OK(0, "spacing off");
    OK(0, "spacing on");
    sbx_sim_free(s);
}

/* ---- in the air ------------------------------------------------------------------ */

/* It rolls along B at taxi speed and is told F shortly before, at or after the
 * corner: it takes the corner when it can still slow down for it, else a wider
 * way. The checks of every step see to it that it does not swerve. */
static void test_late(void)
{
    static const char *const TYPES[] = {"i s h @101 EC55", "i s p @101 C172", "i l j @101 A320", "i h j @101 B77W"};
    const sbx_pt corner = {53.42289, -6.26859}, further = {53.42687, -6.26905}; /* the first part of F */
    size_t i;
    int ft;
    for (i = 0; i < sizeof TYPES / sizeof *TYPES; i++) {
        T_CASE(TYPES[i]);
        for (ft = -90; ft <= 210; ft += 15) {
            sbx_sim *s = play_start(3); /* checks from the start */
            uint32_t id = play_add(s, TYPES[i]);
            double from = 0.0, most = 0.0, beside = 1e9, turned = 0.0;
            int k;
            OK(id, "moveto 53.42340 -6.27793");
            OK(id, "taxi b b7");
            for (k = 0; k < 600; k++) {
                const ac *c;
                play_step(s);
                c = (const ac *)play_at(s, id);
                from = sbx_to_xy(&s->g.pl, corner).x - c->p.x;
                if (from < ft)
                    break;
            }
            T_ASSERT(k < 600 && play_at(s, id)->gs_kt > 5.0);
            OK(id, "taxi f");
            for (k = 0; k < 1500 && play_at(s, id)->pos.lat < 53.4255; k++) {
                const sbx_ac *a;
                play_step(s);
                a = play_at(s, id);
                most = fmax(most, fabs(a->turn_dps) * RAD * a->gs_kt * KT);
                turned += fabs(a->turn_dps) * 0.2;
            }
            {
                xy p = ((const ac *)play_at(s, id))->p, a = sbx_to_xy(&s->g.pl, corner);
                xy b = sbx_to_xy(&s->g.pl, further);
                beside = fabs(p.x - a.x - (b.x - a.x) * (p.y - a.y) / (b.y - a.y));
            }
            t_checks++;
            if (k == 1500 || beside > 3.0 || most > 9.0 || turned > (ft >= 30 ? 200.0 : 330.0)) /* no loop on the spot */
                t_fail(__FILE__, __LINE__, "told %d ft before the corner: %.0f ft beside F, %.1f ft/s2 sideways, turned %.0f degrees",
                       ft, beside, most, turned);
            T_EQ_INT(play_check.circles, 0);
            sbx_sim_free(s);
        }
    }
}

static void test_air(void)
{
    static const char *const slower[] = {"spd 100", "ds 95", "is 105", "slow 90", "sl 92", "speed 100"};
    static const double kt[] = {100, 95, 105, 90, 92, 100};
    sbx_sim *s = play_start(13);
    uint32_t id = play_add(s, "v s p -180 6 3000 C172"), g = play_add(s, "v s p @GA1 C172"), h, j;
    xy was, to;
    double sum = 0.0, last;
    int i;
    T_CASE("nothing of it on the ground");
    NO(g, "fh 100", "Not airborne or taking off.");
    NO(g, "tl 100", "Not airborne or taking off.");
    NO(g, "tr 100", "Not airborne or taking off.");
    NO(g, "fph", "Not airborne.");
    NO(g, "cm 2000", "Not airborne or taking off.");
    NO(g, "spd 100", "Not airborne or taking off.");
    NO(g, "dct 28l", "Not airborne.");
    NO(g, "app 28l", "Not airborne.");
    NO(g, "orbit l", "Not airborne.");
    NO(g, "land", "Not a helo.");
    NO(g, "fhn 100", "Not airborne.");
    NO(g, "sln 100", "Not airborne.");

    T_CASE("headings");
    OK(id, "fh 45");
    play_run(s, 60);
    T_ASSERT(off(mag(s, id), 45.0) < 0.5);
    OK(id, "tl 90"); /* the long way */
    for (i = 0, last = play_at(s, id)->hdg; i < 600; i++) {
        play_step(s);
        sum += sbx_angle(last, play_at(s, id)->hdg);
        last = play_at(s, id)->hdg;
    }
    NEAR(sum, -315.0, 1.0);
    OK(id, "tr 80");
    for (i = 0, sum = 0.0; i < 700; i++) {
        play_step(s);
        sum += sbx_angle(last, play_at(s, id)->hdg);
        last = play_at(s, id)->hdg;
    }
    NEAR(sum, 350.0, 1.0);
    NO(id, "fh 361", "Invalid heading.");
    NO(id, "tl", "Invalid heading.");
    NO(id, "tr x", "Invalid heading.");
    OK(id, "fh 200");
    play_run(s, 15);
    OK(id, "fph"); /* stops the turn */
    play_run(s, 8);
    last = mag(s, id);
    play_run(s, 30);
    T_ASSERT(off(mag(s, id), last) < 0.5 && off(last, 200.0) > 20.0);
    OK(id, "fch");

    T_CASE("altitude and speed");
    OK(id, "cm 4000");
    play_run(s, 60);
    T_ASSERT(play_at(s, id)->vs_fpm > 300.0);
    play_run(s, 100);
    NEAR(play_at(s, id)->alt_ft, 4000.0, 2.0);
    OK(id, "dm 2500");
    play_run(s, 200);
    NEAR(play_at(s, id)->alt_ft, 2500.0, 2.0);
    NO(id, "cm 100", "Specified altitude is below field elevation.");
    NO(id, "cm high", "Invalid altitude.");
    for (i = 0; i < 6; i++) {
        OK(id, slower[i]);
        play_run(s, 30);
        NEAR(play_at(s, id)->gs_kt, kt[i], 0.5);
    }
    NO(id, "spd x", "Invalid speed.");
    SAYS(id, "spd 900", "Unable 900 knots, flying ");
    play_run(s, 60);
    T_ASSERT(play_at(s, id)->gs_kt < 170.0);
    OK(id, "spd 100");

    T_CASE("direct to a point anywhere around it");
    for (i = 0; i < 48; i++) {
        double v, away = (i / 16 == 0 ? 0.3 : i / 16 == 1 ? 1.0 : 4.0) * NM_FT;
        char line[80];
        const ac *c = sim_get(s, id);
        sbx_pt q;
        unsigned k;
        to = xy_go(c->p, (i % 16) * 22.5, away);
        q = sbx_from_xy(&s->g.pl, to);
        play_heard[0] = '\0';
        snprintf(line, sizeof line, "dct %.6f %.6f", q.lat, q.lon);
        OK(id, line);
        for (k = 0; k < 3000 && strstr(play_heard, "Passed the point") == NULL; k++)
            play_step(s);
        c = sim_get(s, id);
        v = ac_fps(c);
        t_checks++;
        if (k == 3000 || sbx_xy_dist(c->p, to) > 4.1 * v)
            t_fail(__FILE__, __LINE__, "%s: after %.0f s %.0f ft away, %.0f ft/s", line, k / 5.0, sbx_xy_dist(c->p, to), v);
    }

    T_CASE("direct, orbit");
    NO(id, "dct 99", "Invalid runway.");
    NO(id, "dct @nope", "Unknown parking space.");
    NO(id, "dct 53 x", "Invalid coordinates.");
    NO(id, "dct 10 100", "Too far away.");
    OK(id, "dct 28L");
    to = s->g.rw[1].b;
    for (i = 0; i < 9000 && sbx_xy_dist(sim_get(s, id)->p, to) > 600.0; i++)
        play_step(s);
    T_ASSERT(i < 9000);
    OK(id, "dct @GA1");
    play_run(s, 30);
    OK(id, "dct 53.35 -6.1");
    play_run(s, 90);
    T_ASSERT(off(play_at(s, id)->hdg, sbx_bearing(play_at(s, id)->pos, (sbx_pt){53.35, -6.1})) < 3.0);
    NO(id, "orbit", "Left or right?");
    OK(id, "orbit r");
    play_run(s, 60);
    was = sim_get(s, id)->p;
    T_ASSERT(play_at(s, id)->turn_dps > 1.0);
    for (last = 0.0, i = 0; i < 2000; i++) {
        play_step(s);
        last = fmax(last, sbx_xy_dist(sim_get(s, id)->p, was));
    }
    T_ASSERT(last > 500.0 && last < 2.5 * NM_FT); /* it stays there */
    OK(id, "orbit l");
    play_run(s, 60);
    T_ASSERT(play_at(s, id)->turn_dps < -1.0);
    OK(id, "fh 270");
    play_run(s, 100);
    NEAR(play_at(s, id)->turn_dps, 0.0, 0.01);

    T_CASE("app: the final from here, down and landed");
    j = play_add(s, "i l j -100 14 4000 A320");
    OK(j, "fh 250");
    NO(j, "app 99", "Invalid runway.");
    NO(j, "app", "Invalid runway.");
    OK(j, "app 28r");
    UNTIL(j, SBX_ST_FINAL, 900);
    UNTIL(j, SBX_ST_LANDING, 900);

    T_CASE("app: the altitude it was told, until the glide path");
    for (i = 0; i < 2; i++) { /* a heading that leads to the final, and one that leads away from it */
        rwview rv;
        double lowest = 1e9, hdg = i == 0 ? 250.0 : 330.0;
        j = play_add(s, "i l j -80 18 5000 A320");
        T_EQ_INT(rw_find(&s->g, "28R", &rv), 0);
        OK(j, i == 0 ? "fh 250" : "fh 330");
        OK(j, "cm 3000");
        play_run(s, 45);
        if (i == 0) {
            OK(j, "app 28r");
            T_ASSERT(play_lines == 0);
            play_run(s, 20);
            NEAR(mag(s, j), hdg, 2.0);
        } else {
            SAYS(j, "app 28r", "This heading does not lead to the final.");
        }
        for (last = 0.0; last < 900.0 && sim_get(s, j) != NULL && play_at(s, j)->st != SBX_ST_LANDING; last += 0.2) {
            double out = rv.thr - rw_u(&rv, sim_get(s, j)->p), above = play_at(s, j)->alt_ft - s->apt.field_ft;
            play_step(s);
            /* 3 degrees are 318 feet a mile */
            lowest = fmin(lowest, above - fmin(3000.0 - s->apt.field_ft, out / NM_FT * 318.0));
        }
        T_ASSERT(sim_get(s, j) != NULL && play_at(s, j)->st == SBX_ST_LANDING);
        if (lowest < -250.0)
            t_fail(__FILE__, __LINE__, "%g ft below its altitude or the glide path", -lowest);
        t_checks++;
        sbx_sim_delete(s, j);
    }

    T_CASE("helicopters");
    h = play_add(s, "v s h @GA3 R44");
    SAYS(h, "ctopp 400", "Invalid heading, using due north.");
    play_run(s, 90);
    T_ASSERT(!play_at(s, h)->on_ground && off(mag(s, h), 360.0) < 1.0);
    NO(h, "ctopp", "Not taxiing, parked or holding short.");
    NO(h, "land @nope", "Unknown parking space.");
    OK(h, "land @GA3");
    for (i = 0; i < 4000 && sbx_sim_get(s, h) != NULL; i++)
        play_step(s);
    T_ASSERT(strstr(play_heard, "Deleted: reached parking space GA3.") != NULL);
    h = play_add(s, "v s h -270 3 1200 EC35");
    OK(h, "land"); /* where it is */
    was = sim_get(s, h)->p;
    for (i = 0; i < 3000 && !play_at(s, h)->on_ground; i++)
        play_step(s);
    T_ASSERT(play_at(s, h)->on_ground && sbx_xy_dist(sim_get(s, h)->p, was) < 1.5 * NM_FT);
    /* from high above, it comes down on a way, not from a hover */
    sbx_sim_delete(s, h);
    h = play_add(s, "v s h -270 1 3000 EC35");
    OK(h, "land @GA3");
    for (i = 0; i < 4000 && sbx_sim_get(s, h) != NULL; i++) {
        play_step(s);
        if (sbx_sim_get(s, h) != NULL && play_at(s, h)->alt_ft > s->apt.field_ft + 150.0 && play_at(s, h)->gs_kt < 20.0)
            break;
    }
    T_ASSERT(sbx_sim_get(s, h) == NULL);
    h = play_add(s, "v s h @GA3 EC35");
    OK(h, "ctopp 90");
    play_run(s, 60);
    T_ASSERT(!play_at(s, h)->on_ground && off(mag(s, h), 90.0) < 1.0);

    T_CASE("at once");
    sbx_check_init(&play_check);
    OK(id, "fhn 120");
    T_ASSERT(off(mag(s, id), 120.0) < 0.01);
    NO(id, "fhn x", "Invalid heading.");
    OK(id, "sln 110");
    NEAR(play_at(s, id)->gs_kt, 110.0, 0.01);
    OK(id, "isn 90");
    NEAR(play_at(s, id)->gs_kt, 90.0, 0.01);
    NO(id, "sln x", "Invalid speed.");
    OK(id, "moveto 53.42 -6.27");
    NEAR(sbx_dist_ft(play_at(s, id)->pos, (sbx_pt){53.42, -6.27}), 0.0, 1.0);
    SAYS(id, "getcoords", "53.42000 -6.27000, ");
    NO(id, "moveto 53", "Invalid coordinates.");
    OK(g, "moveto 53.42593 -6.27");
    T_ASSERT(play_at(s, g)->on_ground);
    play_run(s, 5);
    sbx_sim_free(s);
}

/* ---- the pattern -------------------------------------------------------------------- */

static void test_entries(void)
{
    static const struct {
        const char *cmd;
        int st, side;
    } e[] = {{"elc", SBX_ST_CROSSWIND, -1}, {"eld", SBX_ST_DOWNWIND, -1}, {"elb", SBX_ST_BASE, -1}, {"erc", SBX_ST_CROSSWIND, 1},
             {"erd", SBX_ST_DOWNWIND, 1},   {"erb", SBX_ST_BASE, 1},      {"ef", SBX_ST_FINAL, 0}};
    static const char *const from[] = {"-20 8 2000", "-110 7 1500", "-200 6 2500", "-290 9 3000", "-350 4 1300"};
    sbx_sim *s;
    char line[64];
    size_t i, k;
    T_CASE("into the pattern from everywhere, and down");
    for (i = 0; i < sizeof e / sizeof e[0]; i++) {
        s = play_start(20 + i);
        for (k = 0; k < sizeof from / sizeof from[0]; k++) {
            uint32_t id;
            snprintf(line, sizeof line, "v s p %s C172", from[k]);
            id = play_add(s, line);
            snprintf(line, sizeof line, "%s 99", e[i].cmd);
            NO(id, line, "Invalid runway.");
            snprintf(line, sizeof line, "%s 28L", e[i].cmd);
            OK(id, line);
            UNTIL(id, e[i].st, 900);
            if (e[i].side != 0)
                T_EQ_INT(play_at(s, id)->traffic, e[i].side);
            T_EQ_STR(play_at(s, id)->runway, "28L");
            UNTIL(id, SBX_ST_FINAL, 900);
            UNTIL(id, SBX_ST_LANDING, 900);
            sbx_sim_delete_all(s);
            sbx_check_init(&play_check);
        }
        sbx_sim_free(s);
    }
}

/* Taken off from 28L into left traffic, on the upwind. */
static uint32_t in_traffic(sbx_sim *s, const char *type)
{
    char line[80];
    uint32_t id;
    snprintf(line, sizeof line, "v s p @GA1 %s", type);
    id = play_add(s, line);
    OK(id, "taxi g1 m f b b7 28l");
    OK(id, "ctomlt");
    OK(id, "tg");
    UNTIL(id, SBX_ST_UPWIND, 900);
    return id;
}

static void test_pattern(void)
{
    sbx_sim *s = play_start(14);
    uint32_t id = play_add(s, "v s p -180 6 3000 C172"), g = play_add(s, "v s p @GA3 C172");
    double sum, last, low;
    rwview rv;
    int i;
    T_CASE("who is not in the pattern");
    NO(id, "fs", "Not in pattern or arriving.");
    NO(id, "tg", "Not in pattern or arriving.");
    NO(id, "sg 5", "Not in pattern or arriving.");
    NO(id, "la", "Not in pattern or arriving.");
    NO(id, "go", "Not stopping on runway.");
    NO(id, "ga", "Not on final.");
    NO(g, "ga", "Not on final.");
    NO(id, "ext", "Not in pattern.");
    NO(id, "tc", "Not in pattern.");
    NO(id, "td", "Not in pattern.");
    NO(id, "tb", "Not in pattern.");
    NO(id, "msa", "Not in pattern.");
    NO(id, "mna", "Not in pattern.");
    NO(id, "m2", "Not in the pattern.");
    NO(id, "no270", "Not in the pattern.");
    NO(id, "mls", "Not on final.");
    NO(id, "mrs 2", "Not on final.");
    NO(id, "lahso 16", "Not in pattern or arriving.");
    NO(id, "el", "Not landed or on final.");
    NO(id, "er", "Not landed or on final.");
    NO(g, "ml3", "Not airborne.");
    NO(g, "mr3", "Not airborne.");
    NO(id, "mlt", "Not taxiing, holding short, in position, taking off or on final.");
    NO(id, "mrt", "Not taxiing, holding short, in position, taking off or on final.");
    NO(g, "elc 28l", "Not airborne.");
    NO(g, "ef 28l", "Not airborne.");
    NO(id, "ps", "Invalid pattern size.");
    NO(id, "ps 0.4", "Minimum pattern size is 0.5 nautical miles.");
    NO(id, "ps 21", "Maximum pattern size is 20 nautical miles.");
    sbx_sim_delete_all(s);
    sbx_check_init(&play_check);

    T_CASE("legs longer and shorter");
    id = in_traffic(s, "C172");
    T_EQ_INT(rw_find(&s->g, "28L", &rv), 0);
    T_EQ_INT(play_at(s, id)->traffic, -1);
    NO(id, "td", "Not on crosswind leg of pattern.");
    NO(id, "tb", "Not on downwind leg of pattern.");
    OK(id, "ext");
    play_run(s, 150);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_UPWIND); /* on and on */
    OK(id, "tc");
    UNTIL(id, SBX_ST_CROSSWIND, 30);
    NO(id, "tc", "Not on upwind leg of pattern.");
    OK(id, "ext");
    play_run(s, 90);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_CROSSWIND);
    OK(id, "td");
    UNTIL(id, SBX_ST_DOWNWIND, 30);
    NO(id, "tb", "Haven't passed threshold yet.");
    OK(id, "ps 1.5");
    OK(id, "ext");
    while (rw_u(&rv, sim_get(s, id)->p) > -3.0 * NM_FT && play_at(s, id)->st == SBX_ST_DOWNWIND)
        play_step(s);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_DOWNWIND);
    OK(id, "tb");
    UNTIL(id, SBX_ST_BASE, 30);
    NO(id, "ext", "Can only extend upwind, crosswind or downwind leg.");
    UNTIL(id, SBX_ST_FINAL, 200);
    NO(id, "msa", "Already on final.");
    NO(id, "m2", "Not set up to make a 270 to the next leg.");
    UNTIL(id, SBX_ST_UPWIND, 400); /* touched and gone */
    OK(id, "tcn");
    UNTIL(id, SBX_ST_CROSSWIND, 60);
    OK(id, "tdn");
    UNTIL(id, SBX_ST_DOWNWIND, 60);

    T_CASE("360s and 270s");
    play_run(s, 20);
    last = play_at(s, id)->hdg;
    OK(id, "ml3");
    NO(id, "mr3", "Already making a 360.");
    for (i = 0, sum = 0.0; i < 1500 && (sim_get(s, id)->man == MAN_360 || fabs(play_at(s, id)->turn_dps) > 0.01); i++) {
        play_step(s);
        sum += sbx_angle(last, play_at(s, id)->hdg);
        last = play_at(s, id)->hdg;
    }
    NEAR(sum, -360.0, 3.0);
    NO(id, "mrs", "Not on final.");
    OK(id, "mr3");
    for (i = 0, sum = 0.0; i < 1500 && (sim_get(s, id)->man == MAN_360 || fabs(play_at(s, id)->turn_dps) > 0.01); i++) {
        play_step(s);
        sum += sbx_angle(last, play_at(s, id)->hdg);
        last = play_at(s, id)->hdg;
    }
    NEAR(sum, 360.0, 3.0);
    OK(id, "fs");
    UNTIL(id, SBX_ST_FINAL, 900);
    OK(id, "ga");
    UNTIL(id, SBX_ST_UPWIND, 30);
    UNTIL(id, SBX_ST_DOWNWIND, 300);
    OK(id, "m2");
    NO(id, "m270", "Already making a 270 to the next leg.");
    OK(id, "no270");
    NO(id, "no270", "Not set up to make a 270 to the next leg.");
    OK(id, "m270");
    last = play_at(s, id)->hdg;
    for (i = 0, sum = 0.0; i < 3000 && play_at(s, id)->st != SBX_ST_FINAL; i++) {
        play_step(s);
        if (play_at(s, id)->st == SBX_ST_BASE || fabs(play_at(s, id)->turn_dps) > 0.5) {
            sum += sbx_angle(last, play_at(s, id)->hdg);
        }
        last = play_at(s, id)->hdg;
    }
    T_ASSERT(sum > 170.0); /* 270 right to base, 90 left to final: 180 to the right in all */
    UNTIL(id, SBX_ST_LANDING, 400);
    sbx_sim_delete_all(s);
    sbx_check_init(&play_check);

    T_CASE("short approach, S-turns, other sides");
    id = in_traffic(s, "C172");
    OK(id, "mrt"); /* on the upwind: to the other side */
    T_EQ_INT(play_at(s, id)->traffic, 1);
    UNTIL(id, SBX_ST_DOWNWIND, 400);
    play_run(s, 20);
    OK(id, "ml360");
    play_run(s, 200);
    OK(id, "mr360");
    play_run(s, 200);
    OK(id, "msa");
    OK(id, "mna");
    OK(id, "msa");
    UNTIL(id, SBX_ST_FINAL, 400);
    T_ASSERT(rv.thr - rw_u(&rv, sim_get(s, id)->p) < 1.0 * NM_FT);
    NO(id, "mls 3", "Not enough distance remaining on final for 3 s-turns.");
    OK(id, "ps 5");
    OK(id, "mlt");
    OK(id, "la");
    UNTIL(id, SBX_ST_UPWIND, 300);
    UNTIL(id, SBX_ST_FINAL, 1500);
    T_EQ_INT(play_at(s, id)->traffic, -1);
    play_run(s, 20);
    NO(id, "mls 0", "Invalid number of s-turns.");
    OK(id, "mls 2");
    NO(id, "mrs", "Already making s-turns.");
    for (i = 0, low = 0.0, last = 0.0; i < 1500 && play_at(s, id)->st == SBX_ST_FINAL; i++) {
        double w = rw_w(&rv, sim_get(s, id)->p);
        play_step(s);
        low = fmin(low, w);
        last = fmax(last, w);
    }
    T_ASSERT(low < -200.0 && last > 200.0); /* to both sides */
    T_ASSERT(play_at(s, id)->st == SBX_ST_UPWIND || play_at(s, id)->st == SBX_ST_FINAL);

    T_CASE("low approach: down to 200 feet over the runway, no further");
    UNTIL(id, SBX_ST_FINAL, 1500);
    OK(id, "la");
    NO(id, "mrs", "Not established on final.");
    play_run(s, 20);
    OK(id, "sturn");
    play_run(s, 60);
    for (low = 1e9; play_at(s, id)->st == SBX_ST_FINAL;) {
        play_step(s);
        low = fmin(low, play_at(s, id)->alt_ft - 242.0);
    }
    T_ASSERT(low > 170.0 && low < 260.0);
    UNTIL(id, SBX_ST_FINAL, 1500);
    play_run(s, 20);
    OK(id, "sturns 1");
    play_run(s, 5);
    OK(id, "ps 1");

    T_CASE("stop and go");
    NO(id, "sg x", "Invalid number of seconds.");
    OK(id, "sg 12");
    UNTIL(id, SBX_ST_STOPPED, 600);
    T_ASSERT(play_at(s, id)->gs_kt < 0.1);
    NO(id, "ga", "Already landed.");
    play_run(s, 8);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_STOPPED);
    UNTIL(id, SBX_ST_TAKEOFF, 8);
    OK(id, "ps 3");
    UNTIL(id, SBX_ST_FINAL, 1500);
    play_run(s, 20);
    OK(id, "mrs");
    OK(id, "sg");
    OK(id, "ps 1");
    UNTIL(id, SBX_ST_STOPPED, 600);
    play_run(s, 60);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_STOPPED); /* until told */
    OK(id, "go");
    UNTIL(id, SBX_ST_TAKEOFF, 5);
    NO(id, "go", "Not stopping on runway.");
    UNTIL(id, SBX_ST_DOWNWIND, 900);
    while (rw_u(&rv, sim_get(s, id)->p) > -0.2 * NM_FT)
        play_step(s);
    OK(id, "tbn");
    UNTIL(id, SBX_ST_BASE, 60);
    sbx_sim_free(s);
}

/* A slip in an airport's file: a point ten degrees away. */
static void test_far_point(void)
{
    static const char far_away[] = "icao=XFAR\nfield elevation=100\n[RUNWAY 9/27]\n53.0 -6.0\n53.0 -5.97\n"
                                   "[TAXIWAY Z]\n53.002 -5.97\n53.002 -6.0\n63.002 -6.0\n[PARKING 1]\n53.0025 -5.98\n";
    sbx_sim *s;
    sbx_apt a;
    uint32_t id;
    T_CASE("a point far away");
    T_EQ_INT(sbx_apt_read(slice_cstr(far_away), &a, NULL), 0);
    s = play_start_on(&a, 3);
    id = play_add(s, "v s p @1 C172");
    NO(id, "taxi z", "Too far to taxi.");
    sbx_sim_free(s);
    sbx_apt_free(&a);
}

/* The answer to a command already says what it does now, before the next step. */
static void test_right_away(void)
{
    static const struct {
        const char *cmd, *status;
    } now[] = {
        {"cto", "Lining up on 28L, cleared for takeoff"},
        {"hs", "Holding short of 28L"},
        {"pos", "Lining up on 28L"},
        {"hs", "Holding short of 28L"},
        {"ctomlt", "Lining up on 28L, cleared, left traffic"},
        {"ctoc", "Holding short of 28L"},
    };
    sbx_sim *s = play_start(16);
    uint32_t id = play_add(s, "v s p @GA1 C172"), other;
    unsigned i;
    T_CASE("the status right after a command");
    OK(id, "taxi g1 m f b b7 28l");
    T_EQ_STR(play_at(s, id)->status, "Taxiing");
    play_run(s, 30);
    OK(id, "hold");
    T_EQ_STR(play_at(s, id)->status, "Taxiing, stopping");
    play_run(s, 10);
    T_EQ_STR(play_at(s, id)->status, "Holding position");
    OK(id, "res");
    T_EQ_STR(play_at(s, id)->status, "Taxiing");
    UNTIL(id, SBX_ST_HOLD_SHORT, 900);
    for (i = 0; i < sizeof now / sizeof now[0]; i++) {
        OK(id, now[i].cmd);
        T_EQ_STR(play_at(s, id)->status, now[i].status);
    }
    /* somebody stands behind it: no word of taxiing */
    other = play_add(s, "v s p @GA1 C172");
    OK(other, "taxi g1 m f b b7 28l");
    UNTIL(other, SBX_ST_FOLLOW, 900);
    OK(other, "cto");
    T_ASSERT(strncmp(play_at(s, other)->status, "Waiting behind ", 15) == 0);
    T_ASSERT(strstr(play_at(s, other)->status, ", cleared for takeoff on 28L") != NULL);
    OK(other, "taxi b b7 28l");
    T_ASSERT(strncmp(play_at(s, other)->status, "Waiting behind ", 15) == 0);
    OK(other, "pass");
    T_EQ_STR(play_at(s, other)->status, "Taxiing");
    sbx_sim_free(s);
}

/* Two runways and one way off, behind the crossing. */
static const char crossing[] =
    "icao=XCRS\nmagnetic variation=0\nfield elevation=100\npattern elevation=1100\npattern size=1\n"
    "initial climb props=3000\ninitial climb jets=5000\nregistration=E\n"
    "[RUNWAY 9/27]\n53.0 -6.0\n53.0 -5.978\n53.0 -5.971\n53.0 -5.97\n"
    "[RUNWAY 18/36]\n53.01 -5.978\n53.0 -5.978\n52.99 -5.978\n"
    "[TAXIWAY Z]\n53.0 -5.971\n53.004 -5.971\n";

static void test_lahso(void)
{
    static const char *const on[] = {"res", "cross 36"};
    unsigned i;
    T_CASE("holds short of the other runway after landing");
    for (i = 0; i < 2; i++) {
        sbx_sim *s;
        sbx_apt a;
        uint32_t id;
        rwview rv;
        double left;
        T_EQ_INT(sbx_apt_read(slice_cstr(crossing), &a, NULL), 0);
        s = play_start_on(&a, 3);
        id = play_add(s, "v s p 9 5 C172");
        T_EQ_INT(rw_find(&s->g, "9", &rv), 0);
        OK(id, "lahso 36");
        T_ASSERT(strstr(play_at(s, id)->todo, "hold short of ") != NULL);
        UNTIL(id, SBX_ST_STOPPED, 600);
        T_ASSERT(strstr(play_heard, "Holding short of ") != NULL);
        left = sbx_xy_dist(rw_at(&rv, 0.0, 0.0), sbx_to_xy(&s->g.pl, (sbx_pt){53.0, -5.978})) - rw_u(&rv, sim_get(s, id)->p);
        T_ASSERT(left > 150.0 && left < 400.0);
        play_run(s, 60);
        T_EQ_INT(play_at(s, id)->st, SBX_ST_STOPPED); /* until told */
        NO(id, "go", "Not stopping on runway.");
        OK(id, on[i]);
        T_EQ_INT(play_at(s, id)->st, SBX_ST_LANDING);
        UNTIL(id, SBX_ST_CLEAR, 300);
        T_EQ_STR(play_at(s, id)->on, "Z");
        sbx_sim_free(s);
        sbx_apt_free(&a);
    }
}

static void test_landing(void)
{
    sbx_sim *s = play_start(15);
    uint32_t id = play_add(s, "v s p 10R 6 C172");
    rwview rv;
    unsigned i;
    T_CASE("land and hold short");
    T_EQ_INT(rw_find(&s->g, "10R", &rv), 0);
    NO(id, "lahso", "Must specify runway to hold short of.");
    NO(id, "lahso 99", "Runway not found in airport file.");
    NO(id, "lahso 28R", "Runway 10R and runway 28R do not intersect.");
    OK(id, "lahso 34");
    OK(id, "nohold");
    UNTIL(id, SBX_ST_LANDING, 600);
    OK(id, "taxi b2 b f m g1 @GA1");
    play_run(s, 1);
    sbx_sim_delete_all(s);
    sbx_check_init(&play_check);
    id = play_add(s, "v s p 10R 6 C172");
    UNTIL(id, SBX_ST_CLEARING, 600);
    OK(id, "taxi b2 b f m g1 @GA1");
    T_EQ_STR(play_at(s, id)->status, "Leaving 10R");
    play_heard[0] = '\0';
    UNTIL(id, SBX_ST_CLEAR, 60);
    T_ASSERT(strstr(play_heard, "Clear of runway 10R on B2.") != NULL);
    play_run(s, 60);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_CLEAR); /* until told */
    OK(id, "res");
    T_EQ_STR(play_at(s, id)->status, "Taxiing");
    sbx_sim_delete_all(s);
    sbx_check_init(&play_check);
    id = play_add(s, "v s p 10R 6 C172");
    UNTIL(id, SBX_ST_CLEARING, 600);
    OK(id, "taxi b f m g1 @GA1");
    OK(id, "nostop");
    play_heard[0] = '\0';
    for (i = 0; i < 300 && play_heard[0] == '\0'; i++)
        play_step(s);
    T_ASSERT(strstr(play_heard, "Clear of runway 10R on B2.") != NULL);
    UNTIL(id, SBX_ST_TAXI, 10);
    sbx_sim_delete_all(s);
    sbx_check_init(&play_check);
    id = play_add(s, "i l j 28L 6 B738");
    NO(id, "lahso 16", "Unable: only ");

    T_CASE("which side to leave the runway");
    OK(id, "el"); /* there is nothing on that side of 28L: it takes the other */
    OK(id, "er");
    NO(id, "taxi b", "Not taxiing, parked");
    UNTIL(id, SBX_ST_LANDING, 300);
    NO(id, "la", "Not in pattern or arriving.");
    NO(id, "fh 200", "Not airborne or taking off.");
    UNTIL(id, SBX_ST_CLEAR, 200);
    T_EQ_INT(rw_find(&s->g, "28L", &rv), 0);
    T_ASSERT(rw_w(&rv, sim_get(s, id)->p) > 200.0);
    NO(id, "nostop", "Not landed or on final.");
    sbx_sim_delete_all(s);
    sbx_check_init(&play_check);

    T_CASE("nostop: straight on to the stand");
    id = play_add(s, "v s p 28L 4 C172");
    OK(id, "nostop");
    UNTIL(id, SBX_ST_LANDING, 400);
    OK(id, "taxi b4 b f m g1 @GA1");
    while (play_at(s, id)->st == SBX_ST_LANDING || play_at(s, id)->st == SBX_ST_CLEARING)
        play_step(s);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_TAXI);
    play_run(s, 20);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_TAXI);
    sbx_sim_free(s);
}

/* ---- the rest -------------------------------------------------------------------------- */

static void test_others(void)
{
    sbx_sim *s = play_start(16);
    uint32_t id = play_add(s, "v s p -180 6 3000 C172"), b = play_add(s, "v s p @GA1 C172");
    sbx_sim_state st;
    double x;
    T_CASE("transponder");
    OK(id, "sq 3401");
    T_EQ_INT(play_at(s, id)->squawk, 3401);
    NO(id, "sq 3481", "Invalid squawk code.");
    NO(id, "sq 34011", "Invalid squawk code.");
    OK(id, "sqi 4306");
    T_ASSERT(play_at(s, id)->squawk == 4306 && play_at(s, id)->xpdr == SBX_XPDR_IDENT);
    NO(id, "sqi", "Invalid squawk code.");
    play_run(s, 60);
    T_EQ_INT(play_at(s, id)->xpdr, SBX_XPDR_NORMAL); /* that ends by itself */
    OK(id, "id");
    T_EQ_INT(play_at(s, id)->xpdr, SBX_XPDR_IDENT);
    OK(id, "ss");
    T_EQ_INT(play_at(s, id)->xpdr, SBX_XPDR_STANDBY);
    OK(id, "sn");
    T_EQ_INT(play_at(s, id)->xpdr, SBX_XPDR_NORMAL);

    T_CASE("radio");
    play_heard[0] = '\0';
    OK(id, "say 118.605 Ready for departure, 28L; with information K");
    T_EQ_INT(play_khz, 118605);
    T_EQ_STR(play_heard, "Ready for departure, 28L; with information K\n");
    OK(id, "say hello");
    T_EQ_INT(play_khz, 0);
    NO(id, "say", "Say what?");
    NO(id, "say 118.6", "Say what?");

    T_CASE("flight plan");
    OK(id, "fp a320/l 340 eidw nevri ul975 lifff egll");
    T_EQ_STR(play_at(s, id)->type, "A320/L");
    T_ASSERT(play_at(s, id)->rules == 'I' && play_at(s, id)->cruise_ft == 34000);
    T_EQ_STR(play_at(s, id)->dep, "EIDW");
    T_EQ_STR(play_at(s, id)->arr, "EGLL");
    T_EQ_STR(play_at(s, id)->route, "NEVRI UL975 LIFFF");
    OK(id, "vp c172 2500 eidw dct eick");
    T_ASSERT(play_at(s, id)->rules == 'V' && play_at(s, id)->cruise_ft == 2500);
    NO(id, "fp a320 340 eidw", "Not enough parameters. Example: \"fp ");
    NO(id, "vp a320", "Not enough parameters. Example: \"vp ");
    NO(id, "fp a320 high eidw dct egll", "Invalid altitude.");
    NO(id, "fp a320 340 eidw dct somewhere", "The route begins and ends with the airports.");
    OK(id, "remarks request closed traffic");
    T_EQ_STR(play_at(s, id)->remarks, "request closed traffic");
    NO(id, "remarks", "Not enough parameters.");
    OK(id, "rename ein45p");
    T_EQ_STR(play_at(s, id)->callsign, "EIN45P");
    NO(b, "rename EIN45P", "EIN45P is taken.");
    NO(b, "rename e", "is not a callsign, or taken.");
    OK(id, "rename EIN45P");

    T_CASE("pause");
    SAYS(0, "p", "Paused.");
    x = sim_get(s, id)->p.x;
    sbx_sim_step(s);
    sbx_sim_step(s);
    NEAR(sim_get(s, id)->p.x, x, 0.0);
    SAYS(0, "un", "Unpaused.");
    play_run(s, 3);
    T_ASSERT(sim_get(s, id)->p.x != x || sim_get(s, id)->pub.gs_kt > 0.0);
    OK(0, "pause");
    OK(0, "unpause");
    OK(0, "pause");
    OK(0, "unp");
    OK(0, "pause");
    OK(0, "u");
    OK(0, "pause");
    OK(0, "up");
    sbx_sim_get_state(s, &st);
    T_ASSERT(!st.paused);

    T_CASE("counting, time");
    NO(0, "ops", "No operations yet!");
    NO(0, "stats", "No operations yet!");
    s->st.arrivals = 3;
    s->st.departures = 2;
    SAYS(0, "ops", "Total operations: (arr/dep/both) 3/2/5");
    SAYS(0, "stats", "Elapsed time: 1 minutes.");
    NO(0, "in", "How many seconds? 1 to 86400.");
    NO(0, "in 0 p", "How many seconds?");
    NO(0, "in 5", "Which command?");
    NO(0, "in 5 dance", "Invalid command: dance");
    NO(0, "in 5 back 5", "\"back\" cannot wait.");
    NO(0, "in 5 list", "\"list\" cannot wait.");
    NO(0, "in 5 sn", "\"sn\" needs an aircraft.");
    OK(id, "in 5 sq 1234");
    OK(id, "in 5 in 5 sq 4321");
    play_run(s, 6);
    T_EQ_INT(play_at(s, id)->squawk, 1234);
    play_run(s, 5);
    T_EQ_INT(play_at(s, id)->squawk, 4321);
    NO(0, "skip", "How many seconds? 1 to 1800.");
    x = s->st.ms;
    SAYS(0, "skip 100", "Went on 100 seconds.");
    NEAR((double)s->st.ms, x + 100000.0, 0.0);
    NO(0, "back 0", "How many seconds? 1 to 900.");
    SAYS(0, "back 60", "Went back ");
    sbx_sim_get_state(s, &st);
    T_ASSERT(st.paused);
    OK(0, "un");
    sbx_check_init(&play_check);

    T_CASE("switches");
    SAYS(0, "spacing off", "spacing is off.");
    SAYS(0, "spacing", "spacing is off.");
    SAYS(0, "spacing on", "spacing is on.");
    NO(0, "spacing maybe", "On or off?");
    SAYS(0, "autodel off", "autodel is off.");
    NO(0, "autodel x", "On or off?");
    SAYS(0, "autodel on", "autodel is on.");
    NO(0, "reports x", "On or off?");
    SAYS(0, "reports off", "reports is off.");
    OK(0, "reports on");
    OK(0, "seed 7");
    NO(0, "seed", "Which number?");
    OK(0, "appmode approach");
    NO(0, "setairline ab", "An airline has three letters.");
    OK(0, "setairline KLM");
    T_ASSERT(strncmp(play_at(s, play_add(s, "i l j 28R 10"))->callsign, "KLM", 3) == 0);
    SAYS(0, "setairline", "Airliners get the airport's airlines again.");

    T_CASE("gone");
    OK(id, "del");
    play_run(s, 1);
    T_ASSERT(sbx_sim_get(s, id) == NULL);
    NO(id, "del", "");
    SAYS(0, "delall", " aircraft deleted.");
    T_EQ_INT(sbx_sim_count(s), 0);
    sbx_sim_free(s);
}

/* Every name of every command was done above, and all that can be refused
 * were: these cannot. */
static void test_none_forgotten(void)
{
    static const char *const always[] = {"id", "sn", "ss", "p", "un", "delall", "appmode", "getcoords"};
    size_t i, k, n;
    T_CASE("every command, by every name");
    for (i = 0; i < sbx_cmd_count(); i++) {
        const sbx_cmd *c = sbx_cmd_at(i);
        const char *a = c->aliases;
        if (c->flags & SBX_C_DESK)
            continue;
        t_checks++;
        if (!play_done[i][0])
            t_fail(__FILE__, __LINE__, "%s was not done", c->name);
        for (k = 1; *a != '\0'; k++) {
            n = strcspn(a, " ");
            t_checks++;
            if (k >= sizeof play_done[0] || !play_done[i][k])
                t_fail(__FILE__, __LINE__, "%s: %.*s was not done", c->name, (int)n, a);
            a += n + (a[n] == ' ');
        }
        for (k = 0; k < sizeof always / sizeof always[0] && strcmp(always[k], c->name) != 0; k++) {}
        if (k == sizeof always / sizeof always[0] && !play_refused[i])
            t_fail(__FILE__, __LINE__, "%s was not refused", c->name);
    }
}

/* docs/sweatbox-commands.md has every command under its group, in the order of
 * the table, with the same syntax, names and example, and no other. */
static void test_docs(void)
{
    static char doc[60000];
    FILE *f = fopen("docs/sweatbox-commands.md", "rb");
    const char *p = doc, *q;
    size_t i, k, n;
    int group = 0;
    T_CASE("the page about the commands");
    n = f != NULL ? fread(doc, 1, sizeof doc - 1u, f) : 0;
    if (f != NULL)
        fclose(f);
    T_ASSERT(n > 0 && n < sizeof doc - 1u);
    for (i = 0, k = 0; i < n; i++) /* git on Windows ends lines with CR LF */
        if (doc[i] != '\r')
            doc[k++] = doc[i];
    doc[k] = '\0';
    for (i = 0; i < sbx_cmd_count(); i++) {
        const sbx_cmd *c = sbx_cmd_at(i);
        const char *a = c->aliases, *end;
        char entry[400];
        if (c->flags & SBX_C_HIDDEN)
            continue;
        t_checks++;
        q = strstr(p, "\n- **`");
        if (c->group != group) {
            snprintf(entry, sizeof entry, "\n## %s\n", sbx_group_name(c->group));
            group = c->group;
            p = strstr(p, entry);
            if (p == NULL || q == NULL || q < p) {
                t_fail(__FILE__, __LINE__, "want the group \"%s\" before %s", sbx_group_name(c->group), c->name);
                return;
            }
        }
        snprintf(entry, sizeof entry, "- **`%s%s%s`**", c->name, c->params[0] != '\0' ? " " : "", c->params);
        for (n = 0; *a != '\0'; n++) {
            k = strcspn(a, " ");
            snprintf(entry + strlen(entry), sizeof entry - strlen(entry), "%s`%.*s`", n == 0 ? ", also " : ", ", (int)k, a);
            a += k + (a[k] == ' ');
        }
        snprintf(entry + strlen(entry), sizeof entry - strlen(entry), "%s: ", c->flags & SBX_C_EXT ? " (*new*)" : "");
        if (q == NULL || strncmp(q + 1, entry, strlen(entry)) != 0) {
            t_fail(__FILE__, __LINE__, "want \"%s\", there is \"%.80s\"", entry, q != NULL ? q + 1 : "nothing");
            return;
        }
        p = q + 1;
        end = strstr(p, "\n- **`");
        snprintf(entry, sizeof entry, "Example: `%s`.", c->example);
        q = strstr(p, entry);
        if (q == NULL || (end != NULL && q > end))
            t_fail(__FILE__, __LINE__, "%s: want \"%s\"", c->name, entry);
    }
    T_ASSERT(strstr(p, "\n- **`") == NULL);
}

void suite_sbx_obey(void)
{
    memset(play_done, 0, sizeof play_done);
    memset(play_refused, 0, sizeof play_refused);
    test_adding();
    test_ground();
    test_late();
    test_air();
    test_entries();
    test_pattern();
    test_landing();
    test_lahso();
    test_right_away();
    test_far_point();
    test_others();
    test_none_forgotten();
    test_docs();
}
