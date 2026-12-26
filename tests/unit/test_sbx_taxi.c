/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* How aircraft find their way on the ground: routes that leave something out,
 * points beside the taxiways, and pushing back (src/sweatbox/route.c, way.c). */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "crypto_util.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/internal.h"
#include "sweatbox/native.h"

static double mag(const sbx_sim *s, uint32_t id) { return sbx_norm360(play_at(s, id)->hdg + s->g.apt->magvar); }

/* Straight back or onto the taxiway, and then it stands on one, along it. */
static int along_a_taxiway(const sbx_sim *s, uint32_t id)
{
    const ac *c = (const ac *)(const void *)play_at(s, id);
    size_t i, k;
    for (i = 0; i < s->g.apt->ns; i++) {
        const sbx_surface *t = &s->g.apt->s[i];
        for (k = 0; t->kind == SBX_TAXIWAY && k + 1u < t->npt; k++) {
            xy a = sbx_to_xy(&s->g.pl, t->pt[k]), b = sbx_to_xy(&s->g.pl, t->pt[k + 1u]);
            double len = hypot(b.x - a.x, b.y - a.y), dir = xy_bearing(a, b), u, w;
            u = ((c->p.x - a.x) * (b.x - a.x) + (c->p.y - a.y) * (b.y - a.y)) / len;
            w = ((c->p.x - a.x) * (b.y - a.y) - (c->p.y - a.y) * (b.x - a.x)) / len;
            if (u > -5.0 && u < len + 5.0 && fabs(w) < 6.0 &&
                (fabs(sbx_angle(dir, c->pub.hdg)) < 6.0 || fabs(sbx_angle(dir, c->pub.hdg)) > 174.0))
                return 1;
        }
    }
    return 0;
}

static void test_push_everywhere(void)
{
    static const char *const TYPES[][2] = {{"i l j @", " A320"}, {"i h j @", " B77W"}, {"v s p @", " C172"}};
    size_t i, k;
    T_CASE("pushed back from every stand, then to the runway");
    for (k = 0; k < sizeof TYPES / sizeof TYPES[0]; k++) {
        sbx_sim *s = play_start(5);
        for (i = 0; i < s->g.apt->ns; i++) {
            const sbx_surface *st = &s->g.apt->s[i];
            char add[80];
            sbx_pt from;
            uint32_t id;
            if (st->kind != SBX_PARKING || st->name[0] == '\0')
                continue;
            snprintf(add, sizeof add, "%s%s%s", TYPES[k][0], st->name, TYPES[k][1]);
            id = play_add(s, add);
            from = play_at(s, id)->pos;
            OK(id, "push");
            T_EQ_INT(play_at(s, id)->st, SBX_ST_TAXI);
            T_ASSERT(play_like(play_at(s, id)->status, TE(sweatbox_status_pushing_back)));
            play_heard[0] = '\0';
            t_checks++;
            if (!play_until(s, id, SBX_ST_HOLD, 400))
                t_fail(__FILE__, __LINE__, "%s: is not pushed back after 400 s: %s", add, play_at(s, id)->status);
            T_ASSERT(play_was_heard(TE(sweatbox_report_pushed)));
            t_checks++;
            if (!along_a_taxiway(s, id) || play_at(s, id)->on[0] == '\0')
                t_fail(__FILE__, __LINE__, "%s: stands %.5f/%.5f heading %.0f on \"%s\"", add, play_at(s, id)->pos.lat,
                       play_at(s, id)->pos.lon, play_at(s, id)->hdg, play_at(s, id)->on);
            T_ASSERT(sbx_dist_ft(from, play_at(s, id)->pos) < 1500.0);
            OK(id, "taxi 28l");
            t_checks++;
            for (;;) { /* over the runways on its way */
                if (!play_until(s, id, SBX_ST_HOLD_SHORT, 1500)) {
                    t_fail(__FILE__, __LINE__, "%s: does not get to 28L: %s", add, play_at(s, id)->status);
                    break;
                }
                if (strcmp(play_at(s, id)->hold_short, "28L") == 0)
                    break;
                OK(id, "res");
                play_run(s, 5);
            }
            OK(id, "del");
            play_run(s, 1);
        }
        sbx_sim_free(s);
    }
}

static void test_push(void)
{
    sbx_sim *s = play_start(6), *b;
    uint32_t id = play_add(s, "i l j @203 A320");
    sbx_check mine;
    sbx_sim_config cfg;
    char err[200], todo[96];
    buf x;
    int i;

    T_CASE("push: where to, and which way it faces");
    NO(id, "push zz", play_text(TE(sweatbox_route_no_taxiway), "ZZ"));
    NO(id, "push m 400", TE(sweatbox_route_push_how));
    NO(id, "push m 90 90", TE(sweatbox_route_push_how));
    NO(id, "push b7", play_text(TE(sweatbox_route_push_far), "B7"));
    for (i = 0; i < 2; i++) {
        OK(id, i == 0 ? "push m 090" : "pushback m 270");
        copy_str(todo, sizeof todo, play_at(s, id)->todo);
        UNTIL(id, SBX_ST_HOLD, 240);
        T_ASSERT(along_a_taxiway(s, id));
        T_EQ_STR(play_at(s, id)->on, "M");
        T_ASSERT(fabs(sbx_angle(mag(s, id), i == 0 ? 90.0 : 270.0)) < 25.0);
        T_ASSERT(play_like(todo, play_text(TE(sweatbox_todo_push_onto), "M", (int)(mag(s, id) + 0.5)))); /* it said so */
        OK(id, "del");
        play_run(s, 1);
        id = play_add(s, "i l j @203 A320");
    }

    T_CASE("push: only from a standstill, on the ground");
    OK(id, "push m 270");
    play_run(s, 20);
    T_ASSERT(play_at(s, id)->gs_kt > 1.0 && play_at(s, id)->gs_kt < 6.0);
    NO(id, "push", TE(sweatbox_refused_push_moving));
    OK(id, "hold"); /* the tug stops */
    play_run(s, 5);
    T_ASSERT(play_at(s, id)->gs_kt < 0.01);
    OK(id, "res");
    NO(play_add(s, "i l j -90 20 6000 A320"), "push", TE(sweatbox_refused_push_when));

    T_CASE("push: saved in the middle of it, it goes on the same way");
    play_run(s, 5);
    memset(&cfg, 0, sizeof cfg);
    b = sbx_sim_new(&cfg);
    buf_init(&x, 1u << 24);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    T_EQ_INT(sbx_sim_load(b, buf_slice(&x), err, sizeof err), 0);
    buf_free(&x);
    sbx_sim_set_paused(b, 0);
    mine = play_check;
    sbx_check_init(&play_check);
    play_run(b, 90);
    play_check = mine;
    play_run(s, 90);
    T_EQ_INT(play_at(b, id)->st, play_at(s, id)->st);
    T_ASSERT(sbx_dist_ft(play_at(b, id)->pos, play_at(s, id)->pos) < 1.0);
    T_ASSERT(fabs(sbx_angle(play_at(b, id)->hdg, play_at(s, id)->hdg)) < 0.5);
    sbx_sim_free(b);

    T_CASE("push: told to taxi meanwhile, it does so afterwards");
    id = play_add(s, "i l j @101 A320");
    OK(id, "push");
    play_run(s, 10);
    NO(id, "taxi zz", play_text(TE(sweatbox_route_no_taxiway), "ZZ"));
    OK(id, "taxi 28l");
    play_heard[0] = '\0';
    play_run(s, 10);
    T_ASSERT(play_like(play_at(s, id)->status, TE(sweatbox_status_pushing_back)));
    UNTIL(id, SBX_ST_HOLD_SHORT, 1500);
    T_EQ_STR(play_at(s, id)->hold_short, "28L");
    T_ASSERT(!play_was_heard(TE(sweatbox_report_pushed)));
    sbx_sim_free(s);
}

/* What is left out is found, and it holds short of runways nobody said it may cross. */
static void test_finds(void)
{
    sbx_sim *s = play_start(7);
    uint32_t id = play_add(s, "v s p @GA1 C172"), b;
    char said[SAY_MAX];

    T_CASE("two taxiways that do not meet: it finds a way between them, and says so");
    T_EQ_INT(play_cmd(s, id, "taxi m b7 28l"), 0);
    copy_str(said, sizeof said, play_said);
    T_ASSERT(strstr(said, "M") != NULL && strstr(said, "B7") != NULL);
    T_ASSERT(play_like(said, play_text(TE(sweatbox_route_gap), "M", "B7", play_at(s, id)->todo)));
    UNTIL(id, SBX_ST_HOLD_SHORT, 1500);

    sbx_sim_delete_all(s);
    T_CASE("only where to: over a runway, it holds short of that first");
    b = play_add(s, "i l j @101 A320");
    OK(b, "push m 270");
    UNTIL(b, SBX_ST_HOLD, 200);
    OK(b, "taxi @GA10");
    UNTIL(b, SBX_ST_HOLD_SHORT, 1500);
    T_ASSERT(strcmp(play_at(s, b)->hold_short, "16") == 0 || strcmp(play_at(s, b)->hold_short, "34") == 0);
    OK(b, "res");
    play_run(s, 400);
    T_ASSERT(sbx_sim_get(s, b) == NULL); /* at the stand it is taken off */

    T_CASE("named, the runway on the way is crossed as it was before");
    b = play_add(s, "i l j @102 A320");
    OK(b, "taxi f m @GA10");
    T_ASSERT(!play_until(s, b, SBX_ST_HOLD_SHORT, 200));

    T_CASE("the same way as somebody would name it");
    b = play_add(s, "i l j @103 A320");
    OK(b, "taxi 28l");
    T_ASSERT(strstr(play_at(s, b)->todo, "28L") != NULL && strstr(play_at(s, b)->todo, "B7") != NULL);
    sbx_sim_free(s);
}

/* Two runways that meet: one line for both, and none while it is still on the runway. */
static void test_two_runways(void)
{
    static const char TEXT[] = "icao=ZZZZ\nfield elevation=0\n[RUNWAY 09/27]\n53.0 -6.02\n53.0 -6.0\n[RUNWAY 18/36]\n53.01 -6.0012\n"
                               "52.995 -6.0012\n[TAXIWAY A]\n53.008 -6.005\n53.008 -6.0012\n[TAXIWAY B]\n53.002 -6.005\n53.002 -6.004\n"
                               "53.0 -6.0004\n[PARKING P1]\n53.0085 -6.005\n[PARKING P2]\n53.0025 -6.005\n";
    sbx_apt a;
    sbx_sim *s;
    sbx_way w;
    uint32_t id;
    T_ASSERT(sbx_airport_read(slice_make(TEXT, sizeof TEXT - 1), &a, NULL, NULL) == 0);
    (void)sbx_apt_join(&a, -1); /* as the server does */
    s = play_start_on(&a, 9);

    T_CASE("a hold before two runways at once is one, and the clearance is for both");
    id = play_add(s, "i l j @P2 A320");
    OK(id, "taxi 27");
    T_EQ_INT(sbx_sim_way(s, id, &w), 1);
    T_EQ_INT(w.nhold, 1);
    T_EQ_STR(w.hold[0].name, "27");
    T_ASSERT(strstr(play_at(s, id)->todo, "18") == NULL && strstr(play_at(s, id)->todo, "36") == NULL);
    UNTIL(id, SBX_ST_HOLD_SHORT, 300);
    {
        sbx_pt on18 = play_at(s, id)->pos;
        on18.lon = -6.0012;
        T_ASSERT(sbx_dist_ft(play_at(s, id)->pos, on18) > HOLD_RUNWAY_FT); /* not on 18/36 while it waits for 27 */
    }
    OK(id, "pos");
    UNTIL(id, SBX_ST_POSITION, 120);
    OK(id, "del");
    play_run(s, 1);

    T_CASE("asked to hold short of the other one, it does");
    id = play_add(s, "i l j @P2 A320");
    OK(id, "taxi 27 hs 18");
    T_EQ_INT(sbx_sim_way(s, id, &w), 1);
    T_EQ_INT(w.nhold, 2);
    T_EQ_STR(w.hold[0].name, "18");
    OK(id, "del");
    play_run(s, 1);

    T_CASE("along a runway it holds before it, and not once more on it");
    id = play_add(s, "i l j @P1 A320");
    OK(id, "taxi a 18 b 27 hs 18");
    T_EQ_INT(sbx_sim_way(s, id, &w), 1);
    T_EQ_INT(w.nhold, 2);
    T_EQ_STR(w.hold[0].name, "18");
    T_EQ_STR(w.hold[1].name, "27");
    sbx_sim_free(s);
    sbx_apt_free(&a);
}

static double away(const sbx_sim *s, uint32_t id, double lat, double lon)
{
    sbx_pt p;
    p.lat = lat;
    p.lon = lon;
    return sbx_dist_ft(play_at(s, id)->pos, p);
}

static void test_points(void)
{
    sbx_sim *s = play_start(8);
    uint32_t id = play_add(s, "i l j @101 A320");

    T_CASE("to a point, beside the taxiways too");
    NO(id, "taxi 53.426/-6.2641 hs 53.426/-6.2641", TE(sweatbox_route_hold_point));
    OK(id, "taxi 53.42650/-6.25900");
    play_heard[0] = '\0';
    UNTIL(id, SBX_ST_HOLD, 600);
    T_ASSERT(play_was_heard(TE(sweatbox_report_end_point)));
    T_ASSERT(away(s, id, 53.42650, -6.25900) < 8.0);
    T_CASE("through points, in their order, and on over taxiways");
    OK(id, "taxi 53.42700/-6.26100 53.42690/-6.26300 m f b b7 28l");
    T_ASSERT(strstr(play_at(s, id)->todo, "28L") != NULL);
    {
        double near1 = 1e9, near2 = 1e9;
        int k;
        for (k = 0; k < 900 && play_at(s, id)->st != SBX_ST_HOLD_SHORT; k++) {
            play_run(s, 1);
            near1 = fmin(near1, away(s, id, 53.42700, -6.26100));
            near2 = fmin(near2, away(s, id, 53.42690, -6.26300));
        }
        T_ASSERT(near1 < 40.0 && near2 < 40.0);
        T_EQ_STR(play_at(s, id)->hold_short, "28L");
    }
    T_CASE("stuck in the grass, it gets back");
    OK(id, "moveto 53.42480 -6.26200 10");
    OK(id, "taxi @200");
    play_run(s, 900);
    T_ASSERT(sbx_sim_get(s, id) == NULL); /* at the stand it is taken off */
    T_CASE("points that are none");
    id = play_add(s, "i l j @104 A320");
    NO(id, "taxi 99.0/-6.2", "");
    NO(id, "taxi 53.4/-6.2/3", "");
    NO(id, "taxi 40.1/-70.5", "");
    sbx_sim_free(s);
}

/* The way as it is drawn: from where the aircraft was to the end, its holds, and how far it has come. */
static void test_outline(void)
{
    sbx_sim *s = play_start(9);
    uint32_t id = play_add(s, "i l j @101 A320");
    static sbx_way w;
    unsigned was, no;
    size_t i;
    sbx_pt at;

    T_CASE("the way of an aircraft, to be drawn");
    T_EQ_INT(sbx_sim_way(s, id, &w), 0);
    T_EQ_INT(play_at(s, id)->way, 0);
    at = play_at(s, id)->pos;
    OK(id, "taxi f b b7 28l hs b");
    no = play_at(s, id)->way;
    T_ASSERT(no != 0);
    T_EQ_INT(sbx_sim_way(s, id, &w), 1);
    T_EQ_INT(w.no, no);
    T_ASSERT(w.back > 0 && w.back < 9); /* it stands nose in: back first */
    T_ASSERT(w.npt > 3 && w.npt <= SBX_WAY_POINTS && sbx_dist_ft(w.pt[0], at) < 3.0);
    {
        double len = 0.0;
        for (i = 1; i < w.npt; i++)
            len += sbx_dist_ft(w.pt[i - 1], w.pt[i]);
        T_ASSERT(fabs(len - w.length_ft) < 0.02 * w.length_ft);
    }
    T_EQ_INT(w.nhold, 2);
    T_EQ_STR(w.hold[0].name, "B");
    T_EQ_STR(w.hold[1].name, "28L");
    T_ASSERT(w.hold[0].at < w.hold[1].at && w.hold[1].at < w.npt);
    T_EQ_INT(play_at(s, id)->way_held, 3);
    play_run(s, 30);
    was = (unsigned)play_at(s, id)->way_ft;
    T_ASSERT(was > 20);
    OK(id, "cross b");
    play_run(s, 1);
    T_EQ_INT(play_at(s, id)->way_held, 2);
    T_ASSERT((unsigned)play_at(s, id)->way_ft > was);
    T_EQ_INT(play_at(s, id)->way, no);
    OK(id, "taxi f b b4 28l");
    T_ASSERT(play_at(s, id)->way != no);
    OK(id, "del");
    play_run(s, 1);
    id = play_add(s, "i l j @102 A320");
    OK(id, "push");
    T_EQ_INT(sbx_sim_way(s, id, &w), 1);
    T_ASSERT(w.back + 1u == w.npt);
    UNTIL(id, SBX_ST_HOLD, 240);
    T_ASSERT(sbx_dist_ft(w.pt[w.npt - 1u], play_at(s, id)->pos) < 3.0);
    T_EQ_INT(sbx_sim_way(s, id, &w), 0); /* it is there */
    sbx_sim_free(s);
}

static uint32_t called(const sbx_sim *s, const char *callsign)
{
    size_t i;
    for (i = 0; i < sbx_sim_count(s); i++)
        if (strcmp(sbx_sim_at(s, i)->callsign, callsign) == 0)
            return sbx_sim_at(s, i)->id;
    return 0;
}

/* docs/sweatbox-manual.md: its files, and what it says to type. The lesson itself is in tests/gui/sbxui_manual.c. */
static void test_manual(void)
{
    static const char *const TAXI[] = {"taxi 28l", "taxi f1 e1 28l", "push 270", "push"};
    char *file[2];
    size_t n[2];
    sbx_apt a;
    sbx_air air;
    sbx_issues is;
    sbx_sim *s;
    uint32_t id;
    size_t i;
    file[0] = t_read_file("docs/examples/sweatbox/EIDW.airport.json", &n[0]);
    file[1] = t_read_file("docs/examples/sweatbox/EIDW.scenario.json", &n[1]);
    T_ASSERT(file[0] != NULL && file[1] != NULL);
    if (file[0] == NULL || file[1] == NULL)
        return;
    sbx_issues_init(&is);
    T_EQ_INT(sbx_airport_read(slice_make(file[0], n[0]), &a, &is, NULL), 0);
    T_EQ_INT(sbx_scenario_read(slice_make(file[1], n[1]), &air, &is, NULL), 0);
    s = play_start_on(&a, 11);
    T_ASSERT(sbx_sim_add_scenario(s, &air, &is) > 0);
    T_EQ_INT(is.errors + is.warnings, 0);
    sbx_sim_set_paused(s, 0);
    play_run(s, 1);

    T_CASE("the manual: ways and pushing back");
    id = called(s, "EIN123");
    for (i = 0; i < sizeof TAXI / sizeof TAXI[0]; i++) {
        OK(id, TAXI[i]);
    }
    OK(id, "taxi fo k 28r"); /* what is said when something was left out */
    T_ASSERT(play_like(play_said, play_text(TE(sweatbox_route_gap), "FO", "K", "%s")));
    OK(id, "taxi fi c k n1 28r"); /* between these are only taxiways without a name: nothing to say */
    T_ASSERT(!play_like(play_said, play_text(TE(sweatbox_route_gap), "%s", "%s", "%s")));
    OK(called(s, "RYR45P"), "push c 100");
    UNTIL(called(s, "RYR45P"), SBX_ST_HOLD, 200);
    T_EQ_STR(play_at(s, called(s, "RYR45P"))->on, "C");
    T_ASSERT(fabs(sbx_angle(mag(s, called(s, "RYR45P")), 100.0)) < 30.0);

    T_CASE("the manual: exercises");
    id = play_add(s, "i l j @618r");
    OK(id, "taxi @311l");
    UNTIL(id, SBX_ST_HOLD_SHORT, 400);
    T_EQ_STR(play_at(s, id)->hold_short, "16");
    OK(id, "cross 16");
    T_CASE("along 16 to 28L, which meet: one hold, before 16, and none while it is on 16");
    id = play_add(s, "i l j @619c1 A320");
    OK(id, "taxi 28l");
    {
        sbx_way w;
        T_EQ_INT(sbx_sim_way(s, id, &w), 1);
        T_EQ_INT(w.nhold, 1);
        T_EQ_STR(w.hold[0].name, "28L");
        T_ASSERT(strstr(play_at(s, id)->todo, " 16 ") != NULL);
    }
    OK(id, "del");

    T_CASE("the manual: an arrival, and its way to the stand");
    if (called(s, "BAW834") != 0)
        OK(called(s, "BAW834"), "del"); /* it waits right behind the runway */
    id = play_add(s, "i l j 28r 3");
    UNTIL(id, SBX_ST_CLEAR, 300);
    OK(id, "taxi n fo @311l hs 16");
    OK(0, "departures 6");
    OK(0, "arrivals 28r 6 5");
    id = play_add(s, "v s p @GA2 c172");
    OK(id, "taxi 16");
    OK(id, "ctomlt");
    OK(id, "tg");
    id = play_add(s, "i l j -90 20 5000");
    OK(id, "cm 3000");
    OK(id, "fh 260");
    sbx_sim_free(s);
    sbx_air_free(&air);
    sbx_apt_free(&a);
    sbx_issues_free(&is);
    free(file[0]);
    free(file[1]);
}

void suite_sbx_taxi(void)
{
    test_manual();
    test_push();
    test_push_everywhere();
    test_finds();
    test_two_runways();
    test_points();
    test_outline();
}
