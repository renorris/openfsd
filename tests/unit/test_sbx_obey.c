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
        if (!play_like(play_said, (what)))                                                \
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
    T_ASSERT(play_like(play_said, TE(sweatbox_answer_added)));
    T_EQ_STR(play_at(s, id)->status, play_text(TE(sweatbox_status_parked_at), "GA2"));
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
    NO(0, "add", TE(sweatbox_refused_add_missing));
    NO(0, "add i h j", TE(sweatbox_refused_add_missing));
    NO(0, "add v s p -270 10 2500 c172 c152", TE(sweatbox_refused_add_parameters));
    NO(0, "add x s p @GA1", TE(sweatbox_refused_add_rules));
    NO(0, "add v x p @GA1", TE(sweatbox_refused_add_weight));
    NO(0, "add v s x @GA1", TE(sweatbox_refused_add_engine));
    NO(0, "add v h p @GA1", TE(sweatbox_refused_add_combination));
    NO(0, "add v s p @GA99", play_text(TE(sweatbox_refused_add_no_stand), "GA99"));
    NO(0, "add v s p @GA2", play_text(TE(sweatbox_refused_stand_taken), "GA2", sbx_sim_at(s, 0)->callsign));
    NO(0, "add v s p 99", TE(sweatbox_refused_add_fourth));
    NO(0, "add v s p 99 5", TE(sweatbox_refused_no_runway));
    NO(0, "add v s p 28r 0", TE(sweatbox_refused_add_distance));
    NO(0, "add v s p 28r 501", TE(sweatbox_refused_add_distance));
    NO(0, "add v s p -270 10", TE(sweatbox_refused_add_radial_parameters));
    NO(0, "add v s p -400 10 2500", TE(sweatbox_refused_add_radial));
    NO(0, "add v s p -270 x 2500", TE(sweatbox_refused_add_distance));
    NO(0, "add v s p -270 10 x", TE(sweatbox_refused_add_altitude));
    NO(0, "add v s p -270 10 100", play_text(TE(sweatbox_refused_add_low), 100.0, 442.0));

    T_CASE("arrivals, departures");
    sbx_sim_delete_all(s);
    SAYS(0, "arrivals 28r 4 6 jt", TE(sweatbox_answer_arrivals_other));
    T_ASSERT(play_said[0] == '4' && strstr(play_said, " 28R") != NULL);
    T_EQ_INT(sbx_sim_count(s), 4);
    NO(0, "arrivals", TE(sweatbox_refused_arrivals_what));
    NO(0, "arrivals 99 4", TE(sweatbox_refused_no_runway));
    NO(0, "arrivals 28r 51", TE(sweatbox_refused_arrivals_count));
    NO(0, "arrivals 28r 4 1", TE(sweatbox_refused_arrivals_mix));
    NO(0, "arrivals 28r 4 xyz", TE(sweatbox_refused_arrivals_mix));
    sbx_sim_delete_all(s);
    SAYS(0, "departures 3 jpt", play_text(TE(sweatbox_answer_departures_other), 3u, "%s"));
    T_EQ_INT(sbx_sim_count(s), 3);
    NO(0, "departures", TE(sweatbox_refused_departures_count));
    NO(0, "departures 3 q", TE(sweatbox_refused_departures_mix));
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
    NO(id, "hold", TE(sweatbox_refused_not_taxiing));
    T_EQ_STR(play_said, play_text(TE(sweatbox_refused_now), play_at(s, id)->status, TE(sweatbox_refused_not_taxiing)));
    NO(id, "res", TE(sweatbox_refused_not_holding));
    NO(id, "cross", TE(sweatbox_refused_cross_what));
    NO(id, "cross zz", TE(sweatbox_refused_cross_unknown));
    NO(id, "cross 16", TE(sweatbox_refused_cross_not_there));
    NO(id, "nostop", TE(sweatbox_refused_not_landing));
    NO(id, "pass", TE(sweatbox_refused_not_taxiing));
    NO(id, "pos", TE(sweatbox_refused_pos_when));
    NO(id, "hs", TE(sweatbox_refused_hs_when));
    NO(id, "cto", TE(sweatbox_refused_cto_when));
    NO(id, "ctomlt", TE(sweatbox_refused_cto_when));
    NO(id, "ctomrt", TE(sweatbox_refused_cto_when));
    NO(id, "ctoc", TE(sweatbox_refused_not_cleared));
    NO(id, "ctopp", TE(sweatbox_refused_not_helicopter));

    T_CASE("taxi routes that are none");
    NO(id, "taxi", TE(sweatbox_route_nothing));
    NO(id, "taxi zz 28l", play_text(TE(sweatbox_route_no_taxiway), "ZZ"));
    NO(id, "taxi m 99", play_text(TE(sweatbox_route_unknown_step), "99"));
    NO(id, "taxi g1 @nope", play_text(TE(sweatbox_route_no_stand), "NOPE"));
    NO(id, "taxi g1 @GA2 m", TE(sweatbox_route_stand_last));
    NO(id, "taxi g1 g1 m", play_text(TE(sweatbox_route_twice), "G1"));
    NO(id, "taxi g1 m hs @GA2", TE(sweatbox_route_hold_stand));
    copy_str(line, sizeof line, "taxi");
    for (i = 0; i < 101; i++)
        snprintf(line + strlen(line), sizeof line - strlen(line), i % 2 ? " m" : " f");
    NO(id, line, play_text(TE(sweatbox_route_too_many_steps), 100));
    NO(id, "taxi g1 m hs a b b2 b4 b7 f f1 k n n1 n4", play_text(TE(sweatbox_route_too_many_holds), 10));

    T_CASE("push");
    NO(id, "push zz", play_text(TE(sweatbox_route_no_taxiway), "ZZ"));
    OK(id, "push");
    UNTIL(id, SBX_ST_HOLD, 300);
    OK(id, "pushback");
    sbx_sim_free(s);
    s = play_start(12);
    id = play_add(s, "i l j @104 A320");
    NO(id, "push m facing", TE(sweatbox_route_push_facing));
    NO(id, "push m hs f", TE(sweatbox_route_push_how));
    NO(id, "push m pull forward", TE(sweatbox_route_push_how));
    NO(id, "push b7 28l", play_text(TE(sweatbox_route_push_runway), "28L"));
    NO(id, "push 53.4270/-6.2500", TE(sweatbox_route_push_beside));
    NO(id, "push k b", play_text(TE(sweatbox_route_push_room), "K")); /* onto K and back the way it came */
    NO(id, "push k g1", play_text(TE(sweatbox_route_push_runway), "16"));
    OK(id, "push onto f, tail north, pull forward abeam 200"); /* over M, past that place and forward to it */
    T_ASSERT(play_at(s, id)->way > 0 && strstr(play_at(s, id)->todo, "F") != NULL);
    for (i = 0; i < 5 * 600 && !play_like(play_at(s, id)->status, TE(sweatbox_status_pulling)); i++) {
        T_ASSERT(play_at(s, id)->gs_kt < 3.5); /* as fast as somebody walks */
        play_step(s);
    }
    T_ASSERT(play_like(play_at(s, id)->status, TE(sweatbox_status_pulling)));
    UNTIL(id, SBX_ST_HOLD, 300);
    T_ASSERT(fabs(sbx_angle(play_at(s, id)->hdg, 180.0)) < 10.0);
    T_EQ_STR(play_at(s, id)->on, "F");
    OK(id, "push m 98"); /* and on, from a taxiway */
    UNTIL(id, SBX_ST_HOLD, 600);
    T_EQ_STR(play_at(s, id)->on, "M");
    sbx_sim_free(s);
    s = play_start(12);
    id = play_add(s, "v s p @GA1 C172");

    T_CASE("hold, res, cross");
    OK(id, "taxi g1 m f b b7 28l cross 16 hs f");
    T_ASSERT(strstr(play_at(s, id)->todo, "28L") != NULL);
    play_run(s, 40);
    T_ASSERT(play_at(s, id)->gs_kt > 5.0);
    OK(id, "hold");
    play_run(s, 15);
    T_ASSERT(play_at(s, id)->gs_kt < 0.01);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_HOLD);
    NO(id, "hold", TE(sweatbox_refused_holding_already));
    NO(id, "pass", TE(sweatbox_refused_nobody_in_front));
    OK(id, "res");
    play_run(s, 10);
    T_ASSERT(play_at(s, id)->gs_kt > 2.0);
    NO(id, "res", TE(sweatbox_refused_not_holding));
    OK(id, "stop");
    play_run(s, 10);
    OK(id, "res");
    UNTIL(id, SBX_ST_HOLD_SHORT, 400);
    T_EQ_STR(play_at(s, id)->hold_short, "F");
    NO(id, "hold", TE(sweatbox_refused_standing_already));
    NO(id, "pos", play_text(TE(sweatbox_refused_pos_not_there), "F", "F"));
    OK(id, "cross f");
    NO(id, "cross f", TE(sweatbox_refused_cross_not_there));
    NO(id, "cross 28l", TE(sweatbox_refused_at_departure_runway));
    OK(id, "taxi f b b7 28l hs b7"); /* on the way, another way */
    OK(id, "cross b7");              /* before it is there */
    NO(id, "cross b7", TE(sweatbox_refused_cross_not_there));
    NO(id, "ctopp", TE(sweatbox_refused_not_helicopter));
    OK(id, "taxi f b b7 28l hs hb7"); /* a hold point of the airport file */
    OK(id, "cross hb7");
    NO(id, "cross hb7", TE(sweatbox_refused_cross_not_there));

    T_CASE("pos, hs, cto, ctoc and their other names, before it is there");
    OK(id, "pos");
    OK(id, "hs");
    NO(id, "hs", TE(sweatbox_refused_hs_when));
    OK(id, "ph");
    OK(id, "luaw");
    OK(id, "cto 140");
    OK(id, "pos"); /* takes the clearance back, but lines up */
    NO(id, "ctoc", TE(sweatbox_refused_not_cleared));
    OK(id, "ctomrt");
    OK(id, "cancel");
    OK(id, "ctomlt");
    OK(id, "can");
    UNTIL(id, SBX_ST_HOLD_SHORT, 600);
    T_EQ_STR(play_at(s, id)->hold_short, "28L");
    NO(id, "res", TE(sweatbox_refused_at_departure_runway));
    OK(id, "pos");
    UNTIL(id, SBX_ST_POSITION, 60);
    play_run(s, 60);
    NO(id, "pos", TE(sweatbox_refused_pos_already));
    NO(id, "hs", TE(sweatbox_refused_hs_past));
    OK(id, "cto");
    NO(id, "hs", TE(sweatbox_refused_hs_past));
    OK(id, "ctoc");
    OK(id, "cto");
    UNTIL(id, SBX_ST_TAKEOFF, 10);
    play_run(s, 4);
    NO(id, "taxi b", TE(sweatbox_refused_taxi_takeoff));
    NO(id, "cto", TE(sweatbox_refused_taking_off));
    NO(id, "pos", TE(sweatbox_refused_taking_off));
    NO(id, "hs", TE(sweatbox_refused_hs_past));
    OK(id, "ctoc"); /* gives up */
    play_run(s, 30);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_POSITION);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_stopped), "28L")) && play_at(s, id)->gs_kt < 0.01);
    SAYS(id, "cto 999", TE(sweatbox_answer_cto_runway_heading));
    UNTIL(id, SBX_ST_TAKEOFF, 10);
    PLAY_WHILE(play_at(s, id)->gs_kt < 50.0 && play_at(s, id)->st == SBX_ST_TAKEOFF, 60)
        play_step(s);
    NO(id, "ctoc", TE(sweatbox_refused_ctoc_too_fast));
    UNTIL(id, SBX_ST_DEPARTING, 30);
    play_run(s, 60);
    T_ASSERT(off(mag(s, id), to_mag(s, xy_bearing(s->f->g.rw[1].b, s->f->g.rw[1].a))) < 1.0);
    NO(id, "taxi b", TE(sweatbox_refused_taxi_when));
    NO(id, "res", TE(sweatbox_refused_not_on_ground));
    NO(id, "cto", TE(sweatbox_refused_not_on_ground));
    sbx_sim_delete_all(s);

    T_CASE("behind another one: it waits, or passes");
    sbx_check_init(&play_check);
    b = play_add(s, "v s p @GA2 C152");
    id = play_add(s, "v s p @GA1 C172");
    OK(b, "taxi g1 m f b b7 28l cross 16");
    play_run(s, 45);
    OK(b, "hold");
    OK(id, "taxi g1 m f b b7 28l cross 16");
    UNTIL(id, SBX_ST_FOLLOW, 200);
    play_run(s, 20);
    T_ASSERT(play_at(s, id)->gs_kt < 0.01);
    T_ASSERT(sbx_dist_ft(play_at(s, id)->pos, play_at(s, b)->pos) > 40.0);
    NO(id, "res", play_text(TE(sweatbox_refused_waiting_behind), play_at(s, b)->callsign));
    play_run(s, 100);
    T_ASSERT(play_was_heard(TE(sweatbox_report_stopped_behind)));
    snprintf(line, sizeof line, "follow %s", play_at(s, b)->callsign);
    OK(id, line);
    OK(id, "res"); /* that is over */
    snprintf(line, sizeof line, "giveway %s", play_at(s, b)->callsign);
    OK(id, line);
    snprintf(line, sizeof line, "gw %s", play_at(s, b)->callsign);
    OK(id, line);
    snprintf(line, sizeof line, "yield %s", play_at(s, b)->callsign);
    OK(id, line);
    snprintf(line, sizeof line, "behind %s", play_at(s, b)->callsign);
    OK(id, line);
    NO(id, "giveway zz99", play_text(TE(sweatbox_refused_first_unknown), "zz99"));
    NO(id, "follow zz99", play_text(TE(sweatbox_refused_first_unknown), "zz99"));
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
 * corner: it takes the corner when it can still slow down for it, else it turns
 * back onto F from further on, and stays on the pavement if it can. The checks of every step see to it that it does not swerve. */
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
                from = sbx_to_xy(&s->f->g.pl, corner).x - c->p.x;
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
                xy p = ((const ac *)play_at(s, id))->p, a = sbx_to_xy(&s->f->g.pl, corner);
                xy b = sbx_to_xy(&s->f->g.pl, further);
                beside = fabs(p.x - a.x - (b.x - a.x) * (p.y - a.y) / (b.y - a.y));
            }
            t_checks++;
            if (k == 1500 || beside > 3.0 || most > 9.0 || turned > (ft >= 30 ? 260.0 : 360.0)) /* no loop on the spot: 450 */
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
    NO(g, "fh 100", TE(sweatbox_refused_not_flying));
    NO(g, "tl 100", TE(sweatbox_refused_not_flying));
    NO(g, "tr 100", TE(sweatbox_refused_not_flying));
    NO(g, "fph", TE(sweatbox_refused_not_airborne));
    NO(g, "cm 2000", TE(sweatbox_refused_not_flying));
    NO(g, "spd 100", TE(sweatbox_refused_not_flying));
    NO(g, "dct 28l", TE(sweatbox_refused_not_airborne));
    NO(g, "app 28l", TE(sweatbox_refused_not_airborne));
    NO(g, "orbit l", TE(sweatbox_refused_not_airborne));
    NO(g, "land", TE(sweatbox_refused_not_helicopter));
    NO(g, "fhn 100", TE(sweatbox_refused_not_airborne));
    NO(g, "sln 100", TE(sweatbox_refused_not_airborne));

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
    NO(id, "fh 361", TE(sweatbox_refused_heading));
    NO(id, "tl", TE(sweatbox_refused_heading));
    NO(id, "tr x", TE(sweatbox_refused_heading));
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
    NO(id, "cm 100", play_text(TE(sweatbox_refused_below_field), 100.0, 242.0));
    NO(id, "cm high", TE(sweatbox_refused_altitude));
    for (i = 0; i < 6; i++) {
        OK(id, slower[i]);
        play_run(s, 30);
        NEAR(fly_own_kt(sim_get(s, id)), kt[i], 0.5); /* and nobody keeps it exactly: test_sbx_steady.c */
    }
    NO(id, "spd x", TE(sweatbox_refused_speed));
    SAYS(id, "spd 900", TE(sweatbox_answer_speed));
    T_ASSERT(strstr(play_said, " 900 ") != NULL);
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
        q = sbx_from_xy(&s->f->g.pl, to);
        play_heard[0] = '\0';
        snprintf(line, sizeof line, "dct %.6f %.6f", q.lat, q.lon);
        OK(id, line);
        for (k = 0; k < 3000 && !play_was_heard(TE(sweatbox_report_passed_point)); k++)
            play_step(s);
        c = sim_get(s, id);
        v = ac_fps(c);
        t_checks++;
        if (k == 3000 || sbx_xy_dist(c->p, to) > 4.1 * v)
            t_fail(__FILE__, __LINE__, "%s: after %.0f s %.0f ft away, %.0f ft/s", line, k / 5.0, sbx_xy_dist(c->p, to), v);
    }

    T_CASE("direct, orbit");
    NO(id, "dct", TE(sweatbox_refused_place_which));
    NO(id, "dct 99", TE(sweatbox_refused_runway));
    NO(id, "dct @nope", TE(sweatbox_refused_stand));
    NO(id, "dct 53 x", TE(sweatbox_refused_coordinates));
    NO(id, "dct 10 100", TE(sweatbox_refused_too_far));
    OK(id, "dct 28L");
    to = s->f->g.rw[1].b;
    for (i = 0; i < 9000 && sbx_xy_dist(sim_get(s, id)->p, to) > 600.0; i++)
        play_step(s);
    T_ASSERT(i < 9000);
    OK(id, "dct @GA1");
    play_run(s, 30);
    OK(id, "dct 53.35 -6.1");
    play_run(s, 90);
    T_ASSERT(off(play_at(s, id)->hdg, sbx_bearing(play_at(s, id)->pos, (sbx_pt){53.35, -6.1})) < 3.0);
    NO(id, "orbit", TE(sweatbox_refused_orbit_which));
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
    NO(j, "app 99", TE(sweatbox_refused_runway));
    OK(j, "app"); /* to the active runway */
    T_EQ_STR(play_at(s, j)->runway, "28R");
    OK(j, "app 28r");
    UNTIL(j, SBX_ST_FINAL, 900);
    UNTIL(j, SBX_ST_LANDING, 900);

    T_CASE("app: the altitude it was told, until the glide path");
    for (i = 0; i < 2; i++) { /* a heading that leads to the final, and one that leads away from it */
        rwview rv;
        double lowest = 1e9, hdg = i == 0 ? 250.0 : 330.0;
        j = play_add(s, "i l j -80 18 5000 A320");
        T_EQ_INT(rw_find(&s->f->g, "28R", &rv), 0);
        OK(j, i == 0 ? "fh 250" : "fh 330");
        OK(j, "cm 3000");
        play_run(s, 45);
        if (i == 0) {
            OK(j, "app 28r");
            T_ASSERT(play_lines == 0);
            play_run(s, 20);
            NEAR(mag(s, j), hdg, 2.0);
        } else {
            SAYS(j, "app 28r", TE(sweatbox_answer_app_turns));
        }
        for (last = 0.0; last < 900.0 && sim_get(s, j) != NULL && play_at(s, j)->st != SBX_ST_LANDING; last += 0.2) {
            double out = rv.thr - rw_u(&rv, sim_get(s, j)->p), above = play_at(s, j)->alt_ft - s->f->apt.field_ft;
            play_step(s);
            /* 3 degrees are 318 feet a mile */
            lowest = fmin(lowest, above - fmin(3000.0 - s->f->apt.field_ft, out / NM_FT * 318.0));
        }
        T_ASSERT(sim_get(s, j) != NULL && play_at(s, j)->st == SBX_ST_LANDING);
        if (lowest < -250.0)
            t_fail(__FILE__, __LINE__, "%g ft below its altitude or the glide path", -lowest);
        t_checks++;
        sbx_sim_delete(s, j);
    }

    T_CASE("helicopters");
    OK(0, "autodel on");
    h = play_add(s, "v s h @GA3 R44");
    SAYS(h, "ctopp 400", TE(sweatbox_answer_ctopp_north));
    play_run(s, 90);
    T_ASSERT(!play_at(s, h)->on_ground && off(mag(s, h), 360.0) < 1.0);
    NO(h, "ctopp", TE(sweatbox_refused_ctopp_when));
    NO(h, "land @nope", TE(sweatbox_refused_stand));
    OK(h, "land @GA3");
    for (i = 0; i < 4000 && sbx_sim_get(s, h) != NULL; i++)
        play_step(s);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_notice_deleted_parked), "GA3")));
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
        if (sbx_sim_get(s, h) != NULL && play_at(s, h)->alt_ft > s->f->apt.field_ft + 150.0 && play_at(s, h)->gs_kt < 20.0)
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
    NO(id, "fhn x", TE(sweatbox_refused_heading));
    OK(id, "sln 110");
    NEAR(play_at(s, id)->ias_kt, 110.0, 0.01);
    OK(id, "isn 90");
    NEAR(play_at(s, id)->ias_kt, 90.0, 0.01);
    NO(id, "sln x", TE(sweatbox_refused_speed));
    OK(id, "moveto 53.42 -6.27");
    NEAR(sbx_dist_ft(play_at(s, id)->pos, (sbx_pt){53.42, -6.27}), 0.0, 1.0);
    SAYS(id, "getcoords", TE(sweatbox_answer_coordinates));
    T_ASSERT(strstr(play_said, "53.42000 -6.27000") != NULL);
    NO(id, "moveto 53", TE(sweatbox_refused_coordinates));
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
            NO(id, line, TE(sweatbox_refused_runway));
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
    OK(id, "taxi g1 m f b b7 28l cross 16");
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
    NO(id, "fs", TE(sweatbox_refused_not_arriving));
    NO(id, "tg", TE(sweatbox_refused_not_arriving));
    NO(id, "sg 5", TE(sweatbox_refused_not_arriving));
    NO(id, "la", TE(sweatbox_refused_not_arriving));
    NO(id, "go", TE(sweatbox_refused_not_stopped));
    NO(id, "ga", TE(sweatbox_refused_not_on_final));
    NO(g, "ga", TE(sweatbox_refused_not_on_final));
    NO(id, "ext", TE(sweatbox_refused_not_in_pattern));
    NO(id, "tc", TE(sweatbox_refused_not_in_pattern));
    NO(id, "td", TE(sweatbox_refused_not_in_pattern));
    NO(id, "tb", TE(sweatbox_refused_not_in_pattern));
    NO(id, "msa", TE(sweatbox_refused_not_in_pattern));
    NO(id, "mna", TE(sweatbox_refused_not_in_pattern));
    NO(id, "m2", TE(sweatbox_refused_m2_when));
    NO(id, "no270", TE(sweatbox_refused_m2_when));
    NO(id, "mls", TE(sweatbox_refused_not_on_final));
    NO(id, "mrs 2", TE(sweatbox_refused_not_on_final));
    NO(id, "lahso 16", TE(sweatbox_refused_not_arriving));
    NO(id, "el", TE(sweatbox_refused_not_landing));
    NO(id, "er", TE(sweatbox_refused_not_landing));
    NO(g, "ml3", TE(sweatbox_refused_not_airborne));
    NO(g, "mr3", TE(sweatbox_refused_not_airborne));
    NO(id, "mlt", TE(sweatbox_refused_traffic_when));
    NO(id, "mrt", TE(sweatbox_refused_traffic_when));
    NO(g, "elc 28l", TE(sweatbox_refused_not_airborne));
    NO(g, "ef 28l", TE(sweatbox_refused_not_airborne));
    NO(id, "ps", TE(sweatbox_refused_pattern_size));
    NO(id, "ps 0.4", TE(sweatbox_refused_pattern_small));
    NO(id, "ps 21", TE(sweatbox_refused_pattern_large));
    sbx_sim_delete_all(s);
    sbx_check_init(&play_check);

    T_CASE("legs longer and shorter");
    id = in_traffic(s, "C172");
    T_EQ_INT(rw_find(&s->f->g, "28L", &rv), 0);
    T_EQ_INT(play_at(s, id)->traffic, -1);
    NO(id, "td", TE(sweatbox_refused_not_on_crosswind));
    NO(id, "tb", TE(sweatbox_refused_not_on_downwind));
    OK(id, "ext");
    play_run(s, 150);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_UPWIND); /* on and on */
    OK(id, "tc");
    UNTIL(id, SBX_ST_CROSSWIND, 30);
    NO(id, "tc", TE(sweatbox_refused_not_on_upwind));
    OK(id, "ext");
    play_run(s, 90);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_CROSSWIND);
    OK(id, "td");
    UNTIL(id, SBX_ST_DOWNWIND, 30);
    NO(id, "tb", TE(sweatbox_refused_threshold));
    OK(id, "ps 1.5");
    OK(id, "ext");
    PLAY_WHILE(rw_u(&rv, sim_get(s, id)->p) > -3.0 * NM_FT && play_at(s, id)->st == SBX_ST_DOWNWIND, 600)
        play_step(s);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_DOWNWIND);
    OK(id, "tb");
    UNTIL(id, SBX_ST_BASE, 30);
    NO(id, "ext", TE(sweatbox_refused_ext_leg));
    UNTIL(id, SBX_ST_FINAL, 200);
    NO(id, "msa", TE(sweatbox_refused_already_on_final));
    NO(id, "m2", TE(sweatbox_refused_m2_final));
    UNTIL(id, SBX_ST_UPWIND, 400); /* touched and gone */
    OK(id, "tcn");
    UNTIL(id, SBX_ST_CROSSWIND, 60);
    OK(id, "tdn");
    UNTIL(id, SBX_ST_DOWNWIND, 60);

    T_CASE("360s and 270s");
    play_run(s, 40); /* it has finished its turn and flies along the leg, far from the end of it */
    last = play_at(s, id)->hdg;
    OK(id, "ml3");
    NO(id, "mr3", TE(sweatbox_refused_making_360));
    for (i = 0, sum = 0.0; i < 1500 && (sim_get(s, id)->man == MAN_360 || fabs(play_at(s, id)->turn_dps) > 0.01); i++) {
        play_step(s);
        sum += sbx_angle(last, play_at(s, id)->hdg);
        last = play_at(s, id)->hdg;
    }
    NEAR(sum, -360.0, 3.0);
    NO(id, "mrs", TE(sweatbox_refused_not_on_final));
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
    NO(id, "m270", TE(sweatbox_refused_m2_already));
    OK(id, "no270");
    NO(id, "no270", TE(sweatbox_refused_m2_none));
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
    NO(id, "mls 3", play_text(TE(sweatbox_refused_s_turns_room_other), 3));
    OK(id, "ps 5");
    OK(id, "mlt");
    OK(id, "la");
    UNTIL(id, SBX_ST_UPWIND, 300);
    UNTIL(id, SBX_ST_FINAL, 1500);
    T_EQ_INT(play_at(s, id)->traffic, -1);
    play_run(s, 20);
    NO(id, "mls 0", TE(sweatbox_refused_s_turns_count));
    OK(id, "mls 2");
    NO(id, "mrs", TE(sweatbox_refused_s_turns_already));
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
    NO(id, "mrs", TE(sweatbox_refused_not_established));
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
    NO(id, "sg x", TE(sweatbox_refused_sg_seconds));
    OK(id, "sg 12");
    UNTIL(id, SBX_ST_STOPPED, 600);
    T_ASSERT(play_at(s, id)->gs_kt < 0.1);
    NO(id, "ga", TE(sweatbox_refused_already_landed));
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
    NO(id, "cto", TE(sweatbox_refused_go_again));
    OK(id, "go");
    UNTIL(id, SBX_ST_TAKEOFF, 5);
    NO(id, "go", TE(sweatbox_refused_not_stopped));
    UNTIL(id, SBX_ST_DOWNWIND, 900);
    PLAY_WHILE(rw_u(&rv, sim_get(s, id)->p) > -0.2 * NM_FT, 600)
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
    NO(id, "taxi z", TE(sweatbox_route_too_far));
    sbx_sim_free(s);
    sbx_apt_free(&a);
}

/* The answer to a command already says what it does now, before the next step. */
static void test_right_away(void)
{
    const char *up = play_text(TE(sweatbox_status_lining_up), "28L"), *behind;
    const char *holding = play_text(TE(sweatbox_status_holding_short), "28L");
    const struct {
        const char *cmd, *status;
    } now[] = {
        {"cto", play_text(TE(sweatbox_status_with), up, TE(sweatbox_remark_cleared))},
        {"hs", holding},
        {"pos", up},
        {"hs", holding},
        {"ctomlt", play_text(TE(sweatbox_status_with), up, TE(sweatbox_remark_cleared_left))},
        {"ctoc", holding},
    };
    sbx_sim *s = play_start(16);
    uint32_t id = play_add(s, "v s p @GA1 C172"), other;
    unsigned i;
    T_CASE("the status right after a command");
    OK(id, "taxi g1 m f b b7 28l cross 16");
    T_EQ_STR(play_at(s, id)->status, TE(sweatbox_status_taxiing));
    play_run(s, 30);
    OK(id, "hold");
    T_EQ_STR(play_at(s, id)->status, play_text(TE(sweatbox_status_with), TE(sweatbox_status_taxiing),
                                                 TE(sweatbox_remark_stopping)));
    play_run(s, 10);
    T_EQ_STR(play_at(s, id)->status, TE(sweatbox_status_holding));
    OK(id, "res");
    T_EQ_STR(play_at(s, id)->status, TE(sweatbox_status_taxiing));
    UNTIL(id, SBX_ST_HOLD_SHORT, 900);
    for (i = 0; i < sizeof now / sizeof now[0]; i++) {
        OK(id, now[i].cmd);
        T_EQ_STR(play_at(s, id)->status, now[i].status);
    }
    /* somebody stands behind it: no word of taxiing */
    other = play_add(s, "v s p @GA1 C172");
    OK(other, "taxi g1 m f b b7 28l cross 16");
    UNTIL(other, SBX_ST_FOLLOW, 900);
    OK(other, "cto");
    behind = play_text(TE(sweatbox_status_waiting_behind), play_at(s, id)->callsign);
    T_EQ_STR(play_at(s, other)->status, play_text(TE(sweatbox_status_with), behind,
                                                    play_text(TE(sweatbox_remark_cleared_on), "28L")));
    OK(other, "taxi b b7 28l");
    T_EQ_STR(play_at(s, other)->status, behind);
    OK(other, "pass");
    T_EQ_STR(play_at(s, other)->status, TE(sweatbox_status_taxiing));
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
        T_EQ_INT(rw_find(&s->f->g, "9", &rv), 0);
        OK(id, "lahso 36");
        T_EQ_STR(play_at(s, id)->todo, play_text(TE(sweatbox_status_with), TE(sweatbox_todo_full_stop),
                                                 play_text(TE(sweatbox_remark_hold_short), "18")));
        UNTIL(id, SBX_ST_STOPPED, 600);
        T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_holding_short), "18")));
        left = sbx_xy_dist(rw_at(&rv, 0.0, 0.0), sbx_to_xy(&s->f->g.pl, (sbx_pt){53.0, -5.978})) - rw_u(&rv, sim_get(s, id)->p);
        T_ASSERT(left > 150.0 && left < 400.0);
        play_run(s, 60);
        T_EQ_INT(play_at(s, id)->st, SBX_ST_STOPPED); /* until told */
        NO(id, "go", TE(sweatbox_refused_not_stopped));
        OK(id, on[i]);
        T_EQ_INT(play_at(s, id)->st, SBX_ST_LANDING);
        UNTIL(id, SBX_ST_CLEAR, 300);
        T_EQ_STR(play_at(s, id)->on, "Z");
        sbx_sim_free(s);
        sbx_apt_free(&a);
    }
}

/* It gets clear of the runway and taxies on, without standing still and without another command. */
static void goes_on(sbx_sim *s, uint32_t id, const char *rw, const char *on, int line)
{
    double slowest = 1e9;
    int i;
    play_heard[0] = '\0';
    for (i = 0; i < 600 && play_at(s, id)->st != SBX_ST_TAXI; i++) {
        play_step(s);
        slowest = fmin(slowest, play_at(s, id)->gs_kt);
        if (play_at(s, id)->st == SBX_ST_CLEAR)
            break;
    }
    t_checks += 3;
    if (play_at(s, id)->st != SBX_ST_TAXI)
        t_fail(__FILE__, line, "\"%s\", not taxiing", play_at(s, id)->status);
    if (slowest < 3.0)
        t_fail(__FILE__, line, "slowed down to %.1f kt", slowest);
    if (!play_was_heard(play_text(TE(sweatbox_report_clear_on), rw, on)))
        t_fail(__FILE__, line, "not clear on %s, but: %s", on, play_heard);
    play_run(s, 20);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_TAXI);
}

static uint32_t another(sbx_sim *s, const char *args)
{
    sbx_sim_delete_all(s);
    sbx_check_init(&play_check);
    return play_add(s, args);
}

static void test_then_taxi(void)
{
    static const char *const path[] = {"taxi b2 b f m g1 @GA1 CROSS 16", /* from where it is */
                                       "taxi b f m g1 @GA1 CROSS 16"};   /* from the taxiway it leaves the runway on */
    sbx_sim *s = play_start(15), *t;
    uint32_t id;
    unsigned i;
    buf saved;
    char err[200];
    OK(0, "autodel off");
    for (i = 0; i < 2; i++) {
        T_CASE("told to taxi on the landing roll");
        id = another(s, "v s p 10R 6 C172");
        UNTIL(id, SBX_ST_LANDING, 600);
        OK(id, path[i]);
        goes_on(s, id, "10R", i == 0 ? "B2" : "B4", __LINE__);
        UNTIL(id, SBX_ST_PARKED, 1200);
        T_CASE("told to taxi as it leaves the runway");
        id = another(s, "v s p 10R 6 C172");
        UNTIL(id, SBX_ST_CLEARING, 600);
        OK(id, path[i]);
        T_EQ_STR(play_at(s, id)->status, play_text(TE(sweatbox_status_leaving), "10R"));
        goes_on(s, id, "10R", "B2", __LINE__);
        UNTIL(id, SBX_ST_PARKED, 1200);

        T_CASE("told to taxi, and to hold position on its way off");
        id = another(s, "v s p 10R 6 C172");
        UNTIL(id, SBX_ST_CLEARING, 600);
        OK(id, path[i]);
        OK(id, "hold");
        play_run(s, 60);
        T_EQ_INT(play_at(s, id)->st, SBX_ST_HOLD);
        T_ASSERT(play_at(s, id)->gs_kt < 0.1);
        OK(id, "res");
        T_EQ_INT(play_at(s, id)->st, SBX_ST_CLEARING);
        play_run(s, 3);
        goes_on(s, id, "10R", "B2", __LINE__);

        T_CASE("told to hold position on its way off, then to taxi");
        id = another(s, "v s p 10R 6 C172");
        UNTIL(id, SBX_ST_CLEARING, 600);
        OK(id, "hold");
        UNTIL(id, SBX_ST_HOLD, 60);
        OK(id, path[i]);
        T_EQ_INT(play_at(s, id)->st, SBX_ST_CLEARING);
        play_run(s, 3);
        goes_on(s, id, "10R", "B2", __LINE__);
    }
    T_CASE("told to taxi on final: from the runway on");
    for (i = 0; i < 2; i++) {
        id = another(s, "v s p 10R 4 C172");
        OK(id, path[i]);
        T_EQ_STR(play_at(s, id)->todo, play_text("%s, %s", TE(sweatbox_todo_full_stop), play_text(TE(sweatbox_remark_then_taxi), path[i] + 5)));
        UNTIL(id, SBX_ST_LANDING, 600);
        T_ASSERT(sim_get(s, id)->pend[0] != '\0');
        goes_on(s, id, "10R", i == 0 ? "B2" : "B4", __LINE__);
        UNTIL(id, SBX_ST_PARKED, 1200);
    }
    T_CASE("told to taxi on final: what is refused");
    id = another(s, "i l j 10R 6 B738");
    NO(id, "taxi zz", play_text(TE(sweatbox_route_no_taxiway), "ZZ"));
    NO(id, "taxi b2 b f", play_text(TE(sweatbox_refused_exit_late), "B2", "B7")); /* as `exit b2` */
    T_ASSERT(sim_get(s, id)->pend[0] == '\0' && sim_get(s, id)->exit_to < 0);
    OK(id, "tg");
    NO(id, "taxi b", TE(sweatbox_refused_taxi_full_stop));
    OK(id, "fs");
    OK(id, "taxi b7 b");
    T_CASE("told to taxi on final: saved with it");
    memset(&saved, 0, sizeof saved);
    buf_init(&saved, 4u << 20);
    T_EQ_INT(sbx_sim_save(s, &saved), 0);
    t = play_start(18);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&saved), err, sizeof err), 0);
    T_EQ_STR(sim_get(t, id)->pend, "b7 b");
    T_EQ_STR(play_at(t, id)->todo, play_at(s, id)->todo);
    sbx_sim_free(t);
    buf_free(&saved);
    T_CASE("told to taxi on final: it stays through a go-around, as the exit does, and not for another landing");
    OK(id, "exit b7");
    OK(id, "ga");
    T_ASSERT(sim_get(s, id)->pend[0] != '\0' && sim_get(s, id)->exit_to >= 0);
    SAYS(id, "fh 200", TE(sweatbox_answer_taxi_forgotten));
    T_ASSERT(sim_get(s, id)->pend[0] == '\0' && sim_get(s, id)->exit_to < 0);
    NO(id, "taxi b", TE(sweatbox_refused_taxi_when));
    id = another(s, "v s p 10R 4 C172");
    OK(id, "taxi b f");
    SAYS(id, "ef 28l", TE(sweatbox_answer_taxi_forgotten));
    OK(id, "ef 10r");
    OK(id, "taxi b f");
    SAYS(id, "tg", TE(sweatbox_answer_taxi_forgotten));
    T_CASE("told to taxi on final: that way off cannot be taken after all");
    id = another(s, "i l j 10R 4 B738");
    copy_str(sim_get(s, id)->pend, sizeof sim_get(s, id)->pend, "b2 b f");
    UNTIL(id, SBX_ST_LANDING, 600);
    play_heard[0] = '\0';
    UNTIL(id, SBX_ST_CLEAR, 300);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_unable), play_text(TE(sweatbox_route_behind), "B2"))));

    T_CASE("told nothing: it stops when it is clear of the runway");
    id = another(s, "v s p 10R 6 C172");
    UNTIL(id, SBX_ST_CLEARING, 600);
    play_heard[0] = '\0';
    UNTIL(id, SBX_ST_CLEAR, 60);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_clear_on), "10R", "B2")));
    play_run(s, 60);
    T_ASSERT(play_at(s, id)->st == SBX_ST_CLEAR && play_at(s, id)->gs_kt < 0.1);
    OK(id, "taxi b f m g1 @GA1");
    T_EQ_INT(play_at(s, id)->st, SBX_ST_TAXI);
    T_CASE("nostop without taxi instructions");
    id = another(s, "v s p 10R 6 C172");
    OK(id, "nohold");
    UNTIL(id, SBX_ST_CLEAR, 600);
    sbx_sim_free(s);
}

static void test_landing(void)
{
    sbx_sim *s = play_start(15);
    uint32_t id = play_add(s, "v s p 10R 6 C172");
    rwview rv;
    T_CASE("land and hold short");
    T_EQ_INT(rw_find(&s->f->g, "10R", &rv), 0);
    NO(id, "lahso", TE(sweatbox_refused_lahso_what));
    NO(id, "lahso 99", TE(sweatbox_refused_no_runway));
    NO(id, "lahso 28R", play_text(TE(sweatbox_refused_lahso_no_crossing), "10R", "28R"));
    OK(id, "cl");
    OK(id, "cl 10r");
    NO(id, "cl 28r", play_text(TE(sweatbox_refused_other_runway), "10R", "28R"));
    OK(id, "lahso 34");
    UNTIL(id, SBX_ST_LANDING, 600);
    sbx_sim_delete_all(s);
    sbx_check_init(&play_check);
    id = play_add(s, "i l j 28L 6 B738");
    NO(id, "lahso 16", TE(sweatbox_refused_lahso_room));

    T_CASE("which side to leave the runway");
    OK(id, "el"); /* there is nothing on that side of 28L: it takes the other */
    OK(id, "er");
    UNTIL(id, SBX_ST_LANDING, 300);
    NO(id, "la", TE(sweatbox_refused_landing_late));
    NO(id, "fh 200", TE(sweatbox_refused_not_flying));
    UNTIL(id, SBX_ST_CLEAR, 200);
    T_EQ_INT(rw_find(&s->f->g, "28L", &rv), 0);
    T_ASSERT(rw_w(&rv, sim_get(s, id)->p) > 200.0);
    NO(id, "nostop", TE(sweatbox_refused_not_landing));
    sbx_sim_delete_all(s);
    sbx_check_init(&play_check);

    T_CASE("nostop: straight on to the stand");
    id = play_add(s, "v s p 28L 4 C172");
    OK(id, "nostop");
    UNTIL(id, SBX_ST_LANDING, 400);
    OK(id, "taxi b4 b f m g1 @GA1");
    PLAY_WHILE(play_at(s, id)->st == SBX_ST_LANDING || play_at(s, id)->st == SBX_ST_CLEARING, 300)
        play_step(s);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_TAXI);
    play_run(s, 20);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_TAXI);
    sbx_sim_free(s);
}

/* `exit`: the way off the runway that it is told, or why not. */
static void test_exit(void)
{
    static const struct {
        const char *add, *cmd, *rw, *on; /* the taxiway it is clear on */
    } told[] = {
        {"v s p 10R 4 C172", "exit b2", "10R", "B2"},
        {"v s p 10R 4 C172", "vacate B4 l", "10R", "B4"},
        {"v s p 10R 4 C172", "exit b7", "10R", "B7"},  /* past the others, to the end */
        {"v s p 28L 4 C172", "exit b4 right", "28L", "B4"}, /* leads back */
        {"i l j 28R 6 B738", "exit n4", "28R", "N4"},
        {"i l j 28R 6 B738", "exit n1", "28R", "N1"},
        {"v s p 34 4 C172", "exit n l", "34", "N"},
        {"v s p 34 4 C172", "exit n r", "34", "N"},
    };
    sbx_sim *s = play_start(17), *t;
    buf saved;
    char err[200];
    uint32_t id;
    rwview rv;
    unsigned i;
    T_CASE("exit: on final");
    for (i = 0; i < sizeof told / sizeof told[0]; i++) {
        char side = told[i].cmd[strlen(told[i].cmd) - 1u];
        id = another(s, told[i].add);
        OK(id, told[i].cmd);
        T_ASSERT(strstr(play_at(s, id)->todo, play_text(TE(sweatbox_remark_exit_at), told[i].on)) != NULL);
        UNTIL(id, SBX_ST_LANDING, 600);
        play_heard[0] = '\0';
        UNTIL(id, SBX_ST_CLEAR, 400);
        t_checks++;
        if (!play_was_heard(play_text(TE(sweatbox_report_clear_on), told[i].rw, told[i].on)))
            t_fail(__FILE__, __LINE__, "%s: %s", told[i].cmd, play_heard);
        T_EQ_INT(sim_get(s, id)->exit_to, -1); /* not for the next landing */
        T_EQ_INT(rw_find(&s->f->g, told[i].rw, &rv), 0);
        if (side == 'l' || side == 'r')
            T_ASSERT((rw_w(&rv, sim_get(s, id)->p) > 0.0) == (side == 'r'));
    }

    T_CASE("exit: what is refused");
    id = another(s, "i l j 10R 6 B738");
    NO(id, "exit", TE(sweatbox_refused_exit_what));
    NO(id, "exit zz", play_text(TE(sweatbox_refused_exit_unknown), "zz"));
    NO(id, "exit b4 up", play_text(TE(sweatbox_refused_exit_side), "B4", "B4"));
    NO(id, "exit n4", play_text(TE(sweatbox_refused_exit_not_there), "N4", "10R", "A, B2, B4, B7"));
    NO(id, "exit b4 r", play_text(TE(sweatbox_refused_exit_not_there), "B4", "10R", "A, B2, B4, B7"));
    NO(id, "exit b2", play_text(TE(sweatbox_refused_exit_late), "B2", "B7"));
    T_EQ_INT(sim_get(s, id)->exit_to, -1);
    UNTIL(id, SBX_ST_LANDING, 300);
    NO(id, "exit b4", play_text(TE(sweatbox_refused_exit_late), "B4", "B7"));
    OK(id, "exit b7");
    UNTIL(id, SBX_ST_CLEARING, 300);
    NO(id, "exit b7", TE(sweatbox_refused_not_landing));
    id = another(s, "i l j 16 6 B738");
    NO(id, "exit n", play_text(TE(sweatbox_refused_exit_too_late), "N"));
    id = another(s, "v s p @GA1");
    NO(id, "exit b4", TE(sweatbox_refused_not_landing));

    T_CASE("exit, el and er: the last one counts");
    id = another(s, "v s p 10R 4 C172");
    OK(id, "exit b7");
    OK(id, "el");
    T_ASSERT(sim_get(s, id)->exit_to < 0 && sim_get(s, id)->exit_side == SBX_TURNOFF_LEFT);
    OK(id, "exit b4");
    T_ASSERT(sim_get(s, id)->exit_to >= 0 && sim_get(s, id)->exit_side == 0);
    OK(id, "ef 10r"); /* the same runway again */
    T_ASSERT(sim_get(s, id)->exit_to >= 0);
    OK(id, "ef 28l"); /* another, and another landing: that exit was not for them */
    T_EQ_INT(sim_get(s, id)->exit_to, -1);
    id = another(s, "v s p 10R 4 C172");
    OK(id, "exit b4");
    OK(id, "tg");
    T_EQ_INT(sim_get(s, id)->exit_to, -1);
    OK(id, "exit b4");
    T_EQ_INT(play_at(s, id)->landing, SBX_LAND_FULL_STOP);

    T_CASE("exit: saved, with a taxi instruction, and told anew on the roll");
    memset(&saved, 0, sizeof saved);
    buf_init(&saved, 4u << 20);
    T_EQ_INT(sbx_sim_save(s, &saved), 0);
    t = play_start(18);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&saved), err, sizeof err), 0);
    T_EQ_INT(sim_get(t, id)->exit_to, sim_get(s, id)->exit_to);
    sbx_sim_free(t);
    buf_free(&saved);
    UNTIL(id, SBX_ST_LANDING, 600);
    OK(id, "taxi b f m g1 @GA1"); /* names no way off: it stays B4 */
    goes_on(s, id, "10R", "B4", __LINE__);
    id = another(s, "v s p 10R 4 C172");
    OK(id, "exit b7");
    UNTIL(id, SBX_ST_LANDING, 600);
    OK(id, "taxi b2 b f m g1 @GA1"); /* names another */
    T_ASSERT(sim_get(s, id)->exit_to < 0);
    goes_on(s, id, "10R", "B2", __LINE__);
    id = another(s, "v s p 10R 4 C172");
    UNTIL(id, SBX_ST_LANDING, 600);
    play_run(s, 2);
    OK(id, "taxi b2 b f m g1 @GA1");
    OK(id, "exit b4"); /* and from there */
    T_ASSERT(sim_get(s, id)->pend[0] != '\0');
    play_heard[0] = '\0';
    UNTIL(id, SBX_ST_TAXI, 200);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_clear_on), "10R", "B4")));

    T_CASE("exit: it cannot make it after all");
    id = another(s, "i l j 10R 4 B738");
    sim_get(s, id)->exit_to = s->f->g.head[sbx_apt_find(&s->f->apt, SBX_TAXIWAY, "B2", NULL)];
    UNTIL(id, SBX_ST_LANDING, 600);
    play_heard[0] = '\0';
    UNTIL(id, SBX_ST_CLEAR, 300);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_exit_missed), "B2")));
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_clear_on), "10R", "B7")));

    T_CASE("exit: from where it has stopped");
    id = another(s, "v s p 10R 4 C172");
    OK(id, "sg");
    UNTIL(id, SBX_ST_STOPPED, 600);
    OK(id, "exit b4");
    T_ASSERT(play_at(s, id)->landing == SBX_LAND_FULL_STOP);
    play_heard[0] = '\0';
    UNTIL(id, SBX_ST_CLEAR, 300);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_clear_on), "10R", "B4")));
    id = another(s, "v s p 28L 4 C172"); /* the way off is behind it */
    OK(id, "sg");
    UNTIL(id, SBX_ST_STOPPED, 600);
    OK(id, "exit b7");
    play_heard[0] = '\0';
    UNTIL(id, SBX_ST_CLEAR, 400);
    t_checks++;
    if (strstr(play_heard, "B7") == NULL)
        t_fail(__FILE__, __LINE__, "%s", play_heard);
    sbx_sim_free(s);
}

/* Does this taxiway of the airport touch that runway? */
static int touches(const sbx_apt *a, const sbx_surface *t, const char *runway)
{
    int r = sbx_apt_find(a, SBX_RUNWAY, runway, NULL);
    size_t k;
    for (k = 0; r >= 0 && t->kind == SBX_TAXIWAY && k < t->npt; k++) {
        const sbx_surface *rw = &a->s[r];
        double all = sbx_dist_ft(rw->pt[0], rw->pt[rw->npt - 1u]);
        if (sbx_dist_ft(rw->pt[0], t->pt[k]) + sbx_dist_ft(t->pt[k], rw->pt[rw->npt - 1u]) < all + 1.0)
            return 1;
    }
    return 0;
}

/* One that lands, told `exit` and then to taxi: on final (when < 0: so many seconds before it touches down) or on the roll. What was
 * accepted is done. named: the taxi instruction names the way off too. 1, or 0: it cannot leave the runway at any taxiway by then. */
static int exit_then_taxi(const sbx_apt *a, const char *add, const char *rw, double when, int named, uint32_t *x)
{
    sbx_sim *s = play_start_on(a, *x);
    uint32_t id = play_add(s, add);
    char line[80], on[SBX_NAME_MAX + 1] = "";
    size_t i, k, stand;
    int done = 0;
    *x = *x * 1664525u + 1013904223u;
    if (when < 0.0) /* it flies 4 miles, at about 2 miles a minute */
        play_run(s, fmax(0.0, 100.0 + when));
    else {
        UNTIL(id, SBX_ST_LANDING, 400);
        play_run(s, when);
    }
    for (i = 0, k = (*x >> 8) % a->ns; i < a->ns && !done; i++, k = (k + 1u) % a->ns) {
        snprintf(line, sizeof line, "exit %s", a->s[k].name);
        done = touches(a, &a->s[k], rw) && play_cmd(s, id, line) == 0;
        snprintf(on, sizeof on, "%s", a->s[k].name);
    }
    if (done) {
        do {
            *x = *x * 1664525u + 1013904223u;
            stand = (*x >> 8) % a->ns;
        } while (a->s[stand].kind != SBX_PARKING);
        T_EQ_STR(play_at(s, id)->exit, on);
        play_run(s, (double)(*x >> 30) * 0.4); /* at once, or a moment later */
        if (sim_get(s, id)->exit_to >= 0) {
            snprintf(line, sizeof line, "taxi %s%s@%s", named ? on : "", named ? " " : "", a->s[stand].name);
            play_heard[0] = '\0';
            OK(id, line);
            for (k = 0; k < 2500 && play_at(s, id)->st != SBX_ST_TAXI && play_at(s, id)->st != SBX_ST_HOLD_SHORT; k++)
                play_step(s);
            t_checks++;
            if (k == 2500 || play_was_heard(play_text(TE(sweatbox_report_unable), "%s")))
                t_fail(__FILE__, __LINE__, "%s, %g s, exit %s, then %s: %s, \"%s\"", add, when, on, line, play_at(s, id)->status, play_heard);
            T_EQ_STR(play_at(s, id)->exit, "");
        }
    }
    sbx_sim_free(s);
    return done;
}

/* A way off that it cannot make it refuses at once. */
static void test_exit_is_made(void)
{
    static const char *const TYPES[][2] = {{"i h j", "b77w"}, {"i h j", "b744"}, {"i l j", "a320"}};
    static const char *const RWS[] = {"16", "10l", "10r"};
    static const double AFTER[] = {-20.0, 0.2, 2.0, 5.0, 12.0};
    unsigned taken = 0, i, k, m;
    sbx_apt a;
    T_CASE("exit: what was accepted is made, with any type and at any time");
    play_manual_airport(&a);
    for (i = 0; i < 9u; i++)
        for (m = 0; m < sizeof AFTER / sizeof AFTER[0]; m++) {
            const rw_exit *e;
            rwview rv;
            size_t n = 1;
            for (k = 0; k < n; k++) {
                char add[40], line[40];
                sbx_sim *q = play_start_on(&a, 7);
                uint32_t to;
                snprintf(add, sizeof add, "%s %s 2 %s", TYPES[i % 3u][0], RWS[i / 3u], TYPES[i % 3u][1]);
                to = play_add(q, add);
                T_EQ_INT(rw_find(&q->f->g, RWS[i / 3u], &rv), 0);
                n = net_exits(&q->f->g, &rv, &e);
                if (AFTER[m] >= 0.0)
                    T_ASSERT(play_until(q, to, SBX_ST_LANDING, 300));
                play_run(q, fabs(AFTER[m]));
                snprintf(line, sizeof line, "exit %s", a.s[e[k].surf].name);
                play_heard[0] = '\0';
                if (play_cmd(q, to, line) == 0) {
                    taken++;
                    PLAY_WHILE(play_at(q, to)->st == SBX_ST_FINAL || play_at(q, to)->st == SBX_ST_LANDING, 600)
                        play_step(q);
                    t_checks++;
                    if (play_was_heard(play_text(TE(sweatbox_report_exit_missed), a.s[e[k].surf].name)))
                        t_fail(__FILE__, __LINE__, "%s, %g s after the touchdown: \"%s\" was accepted and missed", add, AFTER[m], line);
                }
                sbx_sim_free(q);
            }
        }
    T_ASSERT(taken > 60);
    sbx_apt_free(&a);
}

static void test_exit_and_taxi(void)
{
    static const char *const RW[] = {"28R", "28L", "10R", "10L", "16", "34"};
    static const char *const TYPE[] = {"A320", "B77W", "AT76", "C172"}, *const HOW[] = {"l j", "h j", "l t", "s p"};
    static const double WHEN[] = {-90.0, -30.0, 0.0, 1.4, 4.0};
    sbx_apt a;
    sbx_sim *s;
    uint32_t id, x = 20261228u;
    size_t r, t, w;
    int n = 0;
    play_manual_airport(&a);
    T_CASE("exit, then taxi: a route that begins with the exit it was told");
    s = play_start_on(&a, 23);
    id = another(s, "i l j 28R 4 A320");
    NO(id, "taxi n5 @401R", play_text(TE(sweatbox_route_behind), "N5")); /* only when it brakes harder than for a taxi instruction */
    T_EQ_STR(play_at(s, id)->exit, "");
    OK(id, "exit n5");
    T_EQ_STR(play_at(s, id)->exit, "N5");
    T_EQ_INT(play_at(s, id)->exit_side, 0);
    OK(id, "taxi n5 @401R");
    T_EQ_STR(play_at(s, id)->exit, "N5"); /* it is no other exit */
    play_heard[0] = '\0';
    UNTIL(id, SBX_ST_TAXI, 500);
    T_ASSERT(!play_was_heard(play_text(TE(sweatbox_report_unable), "%s")));
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_clear_on), "28R", "N5")));
    T_EQ_STR(play_at(s, id)->exit, "");
    T_CASE("exit, then taxi: the side that it was told");
    id = another(s, "i l j 28R 4 A320");
    OK(id, "el");
    T_EQ_INT(play_at(s, id)->exit_side, -1);
    OK(id, "er");
    T_EQ_INT(play_at(s, id)->exit_side, 1);
    OK(id, "exit n6 l");
    T_ASSERT(strcmp(play_at(s, id)->exit, "N6") == 0 && play_at(s, id)->exit_side == -1);
    UNTIL(id, SBX_ST_LANDING, 500);
    play_run(s, 2);
    T_ASSERT(strcmp(play_at(s, id)->exit, "N6") == 0 && play_at(s, id)->exit_side == -1);
    UNTIL(id, SBX_ST_CLEAR, 500);
    T_ASSERT(play_at(s, id)->exit[0] == '\0' && play_at(s, id)->exit_side == 0);
    sbx_sim_free(s);
    T_CASE("exit, then taxi: what was accepted is done");
    for (r = 0; r < sizeof RW / sizeof RW[0]; r++)
        for (t = 0; t < sizeof TYPE / sizeof TYPE[0]; t++)
            for (w = 0; w < sizeof WHEN / sizeof WHEN[0]; w++)
                n += exit_then_taxi(&a, play_text("i %s %s 4 %s", HOW[t], RW[r], TYPE[t]), RW[r], WHEN[w], (x >> 9) % 4u != 0, &x);
    T_ASSERT(n > 90);
    sbx_apt_free(&a);
}

/* The fastest it taxies in so many seconds. */
static double top_speed(sbx_sim *s, uint32_t id, int secs)
{
    double v = 0.0;
    int i;
    for (i = 0; i < 5 * secs; i++) {
        play_step(s);
        v = fmax(v, play_at(s, id)->gs_kt);
    }
    return v;
}

static void test_top_altitude(void) /* what it does to aircraft: test_sbx_top.c */
{
    sbx_sim *s = play_start(18);
    T_CASE("topalt");
    SAYS(0, "topalt lumi 14000", play_text(TE(sweatbox_navcmd_top_set), "LUMI", 14000));
    NO(0, "topalt 14000", play_text(TE(sweatbox_navcmd_top_name), "14000", "topalt lumi 14000"));
    sbx_sim_free(s);
}

static void test_taxi_speed(void)
{
    sbx_sim *s = play_start(18), *t;
    uint32_t id = play_add(s, "i l j @103 B738"), b;
    double usual, v;
    buf saved;
    char err[200];
    unsigned i;
    sbx_sim_state st;
    T_CASE("taxispeed and tspd");
    usual = sim_get(s, id)->t->taxi_kt;
    SAYS(0, "taxispeed", TE(sweatbox_answer_taxi_speed_normal));
    SAYS(id, "tspd", play_text(TE(sweatbox_answer_own_taxi_speed_normal), (int)usual));
    NO(0, "taxispeed 4", play_text(TE(sweatbox_refused_taxi_speed), SBX_TAXI_KT_MIN, SBX_TAXI_KT_MAX, "taxispeed"));
    NO(id, "tspd 41", play_text(TE(sweatbox_refused_taxi_speed), SBX_TAXI_KT_MIN, SBX_TAXI_KT_MAX, "tspd"));
    NO(id, "tspd fast", TE(sweatbox_refused_taxi_speed));
    OK(id, "taxi b 28l");
    NEAR(top_speed(s, id, 120), usual * ground_pace(sim_get(s, id)), 0.5); /* first it is pushed back; each pilot has a pace of their own */
    v = play_at(s, id)->gs_kt;
    SAYS(0, "taxispeed 10", play_text(TE(sweatbox_answer_taxi_speed), 10));
    sbx_sim_get_state(s, &st);
    T_EQ_INT(st.taxi_kt, 10);
    play_run(s, 1);
    T_ASSERT(play_at(s, id)->gs_kt > v - 3.0); /* it brakes, but not hard */
    play_run(s, 15);
    v = top_speed(s, id, 5);
    T_ASSERT(v <= 10.0 && v >= 10.0 * fmin(1.0, ground_pace(sim_get(s, id))) - 0.3);
    SAYS(id, "tspd", play_text(TE(sweatbox_answer_own_taxi_speed), 10));
    OK(id, "tspd 30"); /* its own counts, whatever the session says */
    T_ASSERT(play_at(s, id)->want_kt == 30.0);

    T_CASE("the same after saving");
    memset(&saved, 0, sizeof saved);
    buf_init(&saved, 4u << 20);
    T_EQ_INT(sbx_sim_save(s, &saved), 0);
    t = sbx_sim_new(&s->cfg);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&saved), err, sizeof err), 0);
    sbx_sim_set_paused(t, 0);
    T_ASSERT(t->st.taxi_kt == 10 && sim_get(t, id)->taxi_kt == 30 && sim_get(t, id)->way != NULL);
    for (i = 0; i < 300; i++) {
        play_step(s);
        sbx_sim_step(t);
    }
    T_ASSERT(sim_get(t, id)->s == sim_get(s, id)->s && play_at(t, id)->gs_kt == play_at(s, id)->gs_kt);
    sbx_sim_free(t);
    buf_free(&saved);

    T_CASE("active: which runway, for all");
    OK(0, "active 10r");
    NO(0, "active 05", play_text(TE(sweatbox_refused_no_runway), "05"));
    OK(0, "active auto");

    T_CASE("normal, and the others");
    OK(id, "tspd normal");
    T_ASSERT(play_at(s, id)->want_kt < 0.0);
    OK(0, "taxispeed normal");
    sbx_sim_get_state(s, &st);
    T_EQ_INT(st.taxi_kt, 0);
    OK(id, "tspd 30");
    b = play_add(s, "v s p 10R 4 C172");
    OK(b, "tspd 8"); /* before it has landed */
    T_ASSERT(play_at(s, b)->want_kt < 0.0);
    UNTIL(b, SBX_ST_CLEAR, 400);
    OK(b, "taxi b f m");
    v = top_speed(s, b, 40);
    T_ASSERT(v <= 8.0 && v >= 8.0 * fmin(1.0, ground_pace(sim_get(s, b))) - 0.3);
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
    NO(id, "sq 3481", TE(sweatbox_refused_squawk));
    NO(id, "sq 34011", TE(sweatbox_refused_squawk));
    OK(id, "sqi 4306");
    T_ASSERT(play_at(s, id)->squawk == 4306 && play_at(s, id)->xpdr == SBX_XPDR_IDENT);
    NO(id, "sqi", TE(sweatbox_refused_squawk));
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
    NO(id, "say", TE(sweatbox_refused_say_what));
    NO(id, "say 118.6", TE(sweatbox_refused_say_what));
    OK(id, "contact tower 118.6");
    OK(id, "say hello");
    T_EQ_INT(play_khz, 118600);
    OK(id, "monitor ground");
    NO(id, "contact", TE(sweatbox_refused_contact));

    T_CASE("flight plan");
    OK(id, "fp a320/l 340 eidw nevri ul975 lifff egll");
    T_EQ_STR(play_at(s, id)->type, "A320/L");
    T_ASSERT(play_at(s, id)->rules == 'I' && play_at(s, id)->cruise_ft == 34000);
    T_EQ_STR(play_at(s, id)->dep, "EIDW");
    T_EQ_STR(play_at(s, id)->arr, "EGLL");
    T_EQ_STR(play_at(s, id)->route, "NEVRI UL975 LIFFF");
    OK(id, "vp c172 2500 eidw dct eick");
    T_ASSERT(play_at(s, id)->rules == 'V' && play_at(s, id)->cruise_ft == 2500);
    NO(id, "fp a320 340 eidw",
       play_text(TE(sweatbox_refused_plan_parameters), "fp a320 340 eidw nevri ul975 lifff egll"));
    NO(id, "vp a320", play_text(TE(sweatbox_refused_plan_parameters), "vp c172 2500 eidw dct eick"));
    NO(id, "fp a320 high eidw dct egll", TE(sweatbox_refused_plan_altitude));
    NO(id, "fp a320 340 eidw dct somewhere", TE(sweatbox_refused_plan_airports));
    OK(id, "remarks request closed traffic");
    T_EQ_STR(play_at(s, id)->remarks, "request closed traffic");
    NO(id, "remarks", TE(sweatbox_refused_remarks_parameters));
    OK(id, "rename ein45p");
    T_EQ_STR(play_at(s, id)->callsign, "EIN45P");
    NO(b, "rename EIN45P", play_text(TE(sweatbox_refused_callsign_taken), "EIN45P"));
    NO(b, "rename e", TE(sweatbox_refused_callsign));
    OK(id, "rename EIN45P");

    T_CASE("pause");
    SAYS(0, "p", TE(sweatbox_answer_paused));
    x = sim_get(s, id)->p.x;
    sbx_sim_step(s);
    sbx_sim_step(s);
    NEAR(sim_get(s, id)->p.x, x, 0.0);
    SAYS(0, "un", TE(sweatbox_answer_unpaused));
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
    NO(0, "ops", TE(sweatbox_refused_no_operations));
    NO(0, "stats", TE(sweatbox_refused_no_operations));
    s->st.arrivals = 3;
    s->st.departures = 2;
    x = s->st.ms / 60000.0;
    T_ASSERT(x > 0.5 && x < 1.5);
    SAYS(0, "ops", play_text(TE(sweatbox_answer_ops), 1.0, 3u, 2u, 5u, 3.0 / x, 2.0 / x, 5.0 / x));
    SAYS(0, "stats", play_text(TE(sweatbox_answer_ops), 1.0, 3u, 2u, 5u, 3.0 / x, 2.0 / x, 5.0 / x));
    NO(0, "in", play_text(TE(sweatbox_refused_seconds), 86400));
    NO(0, "in 0 p", TE(sweatbox_refused_seconds));
    NO(0, "in 5", TE(sweatbox_refused_in_which));
    NO(0, "in 5 dance", play_text(TE(sweatbox_refused_command), "dance"));
    NO(0, "in 5 back 5", play_text(TE(sweatbox_refused_cannot_wait), "back"));
    NO(0, "in 5 list", play_text(TE(sweatbox_refused_cannot_wait), "list"));
    NO(0, "in 5 sn", play_text(TE(sweatbox_refused_needs_aircraft), "sn"));
    OK(id, "in 5 sq 1234");
    OK(id, "in 5 in 5 sq 4321");
    play_run(s, 6);
    T_EQ_INT(play_at(s, id)->squawk, 1234);
    play_run(s, 5);
    T_EQ_INT(play_at(s, id)->squawk, 4321);
    OK(id, "in 1 go"); /* without what it is doing: several aircraft answer the same */
    play_heard[0] = '\0';
    play_run(s, 2);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_notice_later), "go", TE(sweatbox_refused_not_stopped))));
    NO(0, "skip", play_text(TE(sweatbox_refused_seconds), 1800));
    x = s->st.ms;
    SAYS(0, "skip 100", play_text(TE(sweatbox_answer_went_on_other), 100));
    NEAR((double)s->st.ms, x + 100000.0, 0.0);
    NO(0, "back 0", play_text(TE(sweatbox_refused_seconds), 900));
    SAYS(0, "back 60", TE(sweatbox_answer_went_back_other));
    sbx_sim_get_state(s, &st);
    T_ASSERT(st.paused);
    OK(0, "un");
    sbx_check_init(&play_check);

    T_CASE("switches");
    SAYS(0, "spacing off", play_text(TE(sweatbox_answer_is_off), "spacing"));
    SAYS(0, "spacing", play_text(TE(sweatbox_answer_is_off), "spacing"));
    SAYS(0, "spacing on", play_text(TE(sweatbox_answer_is_on), "spacing"));
    NO(0, "spacing maybe", TE(sweatbox_refused_on_or_off));
    SAYS(0, "wind 270/15", play_text(TE(sweatbox_answer_wind_by_hand), "EIDW", "270/15")); /* all of it: test_sbx_windsim.c */
    SAYS(0, "wind none", TE(sweatbox_answer_wind_none));
    NO(0, "wind 270", TE(sweatbox_refused_wind));
    SAYS(0, "autodel off", play_text(TE(sweatbox_answer_is_off), "autodel"));
    NO(0, "autodel x", TE(sweatbox_refused_on_or_off));
    SAYS(0, "autodel on", play_text(TE(sweatbox_answer_is_on), "autodel"));
    NO(0, "reports x", TE(sweatbox_refused_on_or_off));
    SAYS(0, "reports off", play_text(TE(sweatbox_answer_is_off), "reports"));
    OK(0, "reports on");
    OK(0, "seed 7");
    NO(0, "seed", TE(sweatbox_refused_seed_which));
    OK(0, "appmode approach");
    NO(0, "setairline ab", TE(sweatbox_refused_airline));
    OK(0, "setairline KLM");
    T_ASSERT(strncmp(play_at(s, play_add(s, "i l j 28R 10"))->callsign, "KLM", 3) == 0);
    SAYS(0, "setairline", TE(sweatbox_answer_airlines_again));

    T_CASE("gone");
    OK(id, "del");
    play_run(s, 1);
    T_ASSERT(sbx_sim_get(s, id) == NULL);
    NO(id, "del", "");
    SAYS(0, "delall", play_text(TE(sweatbox_answer_deleted_other), 2u));
    T_EQ_INT(sbx_sim_count(s), 0);
    sbx_sim_free(s);
}

static void test_parameters(void)
{
    sbx_sim *s = play_start(29);
    uint32_t ground = play_add(s, "v s p @GA1 C172"), air = play_add(s, "v s p -270 10 2500 C172");
    T_CASE("parameters that can be left out, and those that cannot");
    play_parameters(s, ground, air, 0);
    sbx_sim_free(s);
}

/* docs/sweatbox-commands.md has every command under its group, in the order of
 * the table, with the same syntax, names and example, and no other. */
static void test_docs(void)
{
    static char doc[90000];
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
            snprintf(entry, sizeof entry, "\n## %s\n", sbx_group_name(c->group, TEXT_ENGLISH));
            group = c->group;
            p = strstr(p, entry);
            if (p == NULL || q == NULL || q < p) {
                t_fail(__FILE__, __LINE__, "want the group \"%s\" before %s", sbx_group_name(c->group, TEXT_ENGLISH), c->name);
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
    test_then_taxi();
    test_landing();
    test_exit();
    test_exit_is_made();
    test_exit_and_taxi();
    test_taxi_speed();
    test_top_altitude();
    test_lahso();
    test_right_away();
    test_far_point();
    test_others();
    T_CASE("every command, by every name");
    play_none_forgotten(0);
    test_parameters();
    test_docs();
}
