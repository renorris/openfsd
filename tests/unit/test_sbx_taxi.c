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

#define NEAR(got, want, within)                                                                  \
    do {                                                                                         \
        double g_ = (got), w_ = (want);                                                          \
        t_checks++;                                                                              \
        if (!(fabs(g_ - w_) <= (within)))                                                        \
            t_fail(__FILE__, __LINE__, "%s is %g, want %g within %g", #got, g_, w_, (double)(within)); \
    } while (0)

static double mag(const sbx_sim *s, uint32_t id) { return sbx_norm360(play_at(s, id)->hdg + s->f->g.apt->magvar); }

/* Straight back or onto the taxiway, and then it stands on one, along it. */
static int along_a_taxiway(const sbx_sim *s, uint32_t id)
{
    const ac *c = (const ac *)(const void *)play_at(s, id);
    size_t i, k;
    for (i = 0; i < s->f->g.apt->ns; i++) {
        const sbx_surface *t = &s->f->g.apt->s[i];
        for (k = 0; t->kind == SBX_TAXIWAY && k + 1u < t->npt; k++) {
            xy a = sbx_to_xy(&s->f->g.pl, t->pt[k]), b = sbx_to_xy(&s->f->g.pl, t->pt[k + 1u]);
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
        for (i = 0; i < s->f->g.apt->ns; i++) {
            const sbx_surface *st = &s->f->g.apt->s[i];
            char add[80];
            sbx_pt from;
            uint32_t id;
            int over;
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
            for (over = 0;; over++) { /* over the runways on its way */
                if (over == 12 || !play_until(s, id, SBX_ST_HOLD_SHORT, 1500)) {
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
    NO(id, "push b7", TE(sweatbox_route_push_long));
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
    UNTIL(b, SBX_ST_PARKED, 400);

    sbx_sim_delete_all(s);
    T_CASE("named, the runway on the way is one to hold short of too");
    b = play_add(s, "i l j @102 A320");
    OK(b, "taxi f m @GA10");
    UNTIL(b, SBX_ST_HOLD_SHORT, 400);
    T_EQ_STR(play_at(s, b)->hold_short, "34");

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
    UNTIL(id, SBX_ST_PARKED, 900);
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

/* Taxiways with more points than a record has room for: the way that comes now and the one for later are both there, as wholes. */
static void test_many_points(void)
{
    enum { MANY = 900 };
    static sbx_way w, then;
    static const sbx_pt RW[] = {{53.4000, -6.3000}, {53.4000, -6.2700}};
    sbx_apt a;
    sbx_sim *s;
    sbx_surface *f;
    sbx_pt p, end = {0.0, 0.0};
    uint32_t id;
    size_t i, k;
    double worst = 0.0;
    int real = 0;
    T_CASE("the way of an aircraft, along more points than a record holds");
    sbx_apt_init(&a);
    T_ASSERT((f = sbx_apt_add(&a, SBX_RUNWAY, "09", "27")) != NULL && sbx_surface_insert(f, 0, RW[0]) == 0 && sbx_surface_insert(f, 1, RW[1]) == 0);
    T_ASSERT((f = sbx_apt_add(&a, SBX_TAXIWAY, "A", "")) != NULL);
    for (i = 0; f != NULL && i < MANY; i++) { /* 20 ft from point to point, in bends of 100 ft to either side */
        p.lat = 53.4200 + 100.0 / 364567.0 * sin((double)i * 20.0 / 180.0);
        p.lon = -6.2900 + (double)i * 20.0 / 217000.0;
        end = p;
        T_ASSERT(sbx_surface_insert(f, i, p) == 0);
    }
    T_ASSERT((f = sbx_apt_add(&a, SBX_PARKING, "1", "")) != NULL);
    p.lat = 53.4208;
    p.lon = -6.2880;
    T_ASSERT(sbx_surface_insert(f, 0, p) == 0);
    f->have_heading = 1;
    f->heading = 0.0;
    s = play_start_on(&a, 5);
    id = play_add(s, "i l j @1 A320");
    OK(id, "push a facing west");
    OK(id, "taxi a");
    T_EQ_INT(sbx_sim_way(s, id, &w), 1);
    T_EQ_INT(sbx_sim_then(s, id, &then), 1);
    T_ASSERT(w.push && then.npt > 20 && then.npt <= SBX_WAY_POINTS && sbx_dist_ft(then.pt[0], w.pt[w.npt - 1u]) < 3.0);
    T_ASSERT(sbx_dist_ft(then.pt[then.npt - 1u], end) < 60.0 || sbx_dist_ft(then.pt[then.npt - 1u], a.s[1].pt[0]) < 60.0);
    while (play_at(s, id)->st != SBX_ST_HOLD && real++ < 5 * 600)
        play_step(s);
    for (k = 0; k < 5 * 300; k++) { /* and it taxies along it */
        double best = 1e9;
        play_step(s);
        if (play_at(s, id)->st != SBX_ST_TAXI)
            continue;
        p = play_at(s, id)->pos;
        for (i = 1; i < then.npt; i++) {
            double x0 = (then.pt[i - 1u].lon - p.lon) * 217000.0, y0 = (then.pt[i - 1u].lat - p.lat) * 364567.0,
                   x = (then.pt[i].lon - p.lon) * 217000.0 - x0, y = (then.pt[i].lat - p.lat) * 364567.0 - y0,
                   u = fmax(0.0, fmin(1.0, -(x0 * x + y0 * y) / fmax(1e-6, x * x + y * y)));
            best = fmin(best, hypot(x0 + u * x, y0 + u * y));
        }
        worst = fmax(worst, best);
    }
    T_ASSERT(worst > 0.0 && worst < 40.0);
    sbx_sim_free(s);
    sbx_apt_free(&a);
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
    T_EQ_STR(play_at(s, id)->hold_short, "34");
    OK(id, "cross 16");
    T_CASE("along 16 to 28L, which meet: before 16, and on 16 before 28L");
    {
        static const char *const TYPES[] = {"A320", "B77W", "C172"};
        for (i = 0; i < 3; i++) {
            char add[40];
            sbx_way w;
            rwview rv, on;
            const ac *c;
            xy nose;
            OK(0, "active 28l"); /* whatever the others have flown until now */
            snprintf(add, sizeof add, "i l j @619c1 %s", TYPES[i]);
            id = play_add(s, add);
            OK(id, "taxi 28l");
            T_EQ_INT(sbx_sim_way(s, id, &w), 1);
            T_EQ_INT(w.nhold, 2);
            T_EQ_STR(w.hold[0].name, "34");
            T_EQ_STR(w.hold[1].name, "28L");
            T_ASSERT(strstr(play_at(s, id)->todo, " 34 ") != NULL);
            UNTIL(id, SBX_ST_HOLD_SHORT, 900);
            T_EQ_STR(play_at(s, id)->hold_short, "34");
            NO(id, "pos", play_text(TE(sweatbox_refused_pos_not_there), "34", "34")); /* that alone does not let it onto 16 */
            OK(id, "cross 16");
            UNTIL(id, SBX_ST_TAXI, 5);
            UNTIL(id, SBX_ST_HOLD_SHORT, 900);
            T_EQ_STR(play_at(s, id)->hold_short, "28L");
            c = sim_get(s, id);
            T_ASSERT(rw_find(&s->f->g, "28L", &rv) == 0 && rw_find(&s->f->g, "16", &on) == 0);
            nose = xy_go(c->p, c->pub.hdg, c->t->length_ft / 2.0);
            T_ASSERT(fabs(rw_w(&on, c->p)) < 5.0 && fabs(sbx_angle(c->pub.hdg, on.course)) < 2.0); /* in the middle of 16, along it */
            T_ASSERT(fabs(rw_w(&rv, nose)) > 150.0 && fabs(rw_w(&rv, nose)) < 260.0);
            OK(id, "pos");
            UNTIL(id, SBX_ST_POSITION, 200);
            OK(id, "del");
        }
    }

    T_CASE("the manual: an arrival, and its way to the stand");
    if (called(s, "BAW834") != 0)
        OK(called(s, "BAW834"), "del"); /* it waits right behind the runway */
    id = play_add(s, "i l j 28r 3");
    UNTIL(id, SBX_ST_CLEAR, 300);
    OK(id, "taxi n fo @311l hs 16");
    id = play_add(s, "i l j 28r 6");
    UNTIL(id, SBX_ST_FINAL, 60);
    NO(id, "exit n4", play_text(TE(sweatbox_refused_exit_late), "N4", "N5, N6, N7"));
    OK(id, "exit n6");
    UNTIL(id, SBX_ST_LANDING, 300);
    OK(id, "taxi @311l");
    play_heard[0] = '\0';
    UNTIL(id, SBX_ST_TAXI, 200);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_clear_on), "28R", "N6")));
    OK(id, "tspd 15");
    OK(id, "tspd normal");
    OK(0, "taxispeed 15");
    OK(0, "taxispeed normal");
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

/* ---- into the stands ---------------------------------------------------------- */

/* A straight line leads into a stand from behind it. How long is it from the nearest taxiway there, or from up to 300 ft
 * beyond the end of one? 0: there is none. */
static double line_in(const net *g, int stand)
{
    xy p = g->p[g->first[stand]], ahead = xy_dir(g->apt->s[stand].heading);
    double best = 1500.0;
    uint32_t k;
    for (k = 0; k + 1u < g->np; k++) {
        int s = g->surf[k], first = k == g->first[s], last = k + 2u == g->first[s + 1];
        xy a = g->p[k], b = g->p[k + 1u];
        double len = sbx_xy_dist(a, b), wa, wb, t, behind, beyond;
        if (g->apt->s[s].kind != SBX_TAXIWAY || k + 1u >= g->first[s + 1])
            continue;
        wa = (a.x - p.x) * ahead.y - (a.y - p.y) * ahead.x;
        wb = (b.x - p.x) * ahead.y - (b.y - p.y) * ahead.x;
        if (fabs(wa - wb) < 0.2 * len)
            continue;
        t = wa / (wa - wb);
        beyond = t < 0.0 ? -t * len : t > 1.0 ? (t - 1.0) * len : 0.0;
        if (beyond > 300.0 || (t < 0.0 && !first) || (t > 1.0 && !last))
            continue;
        behind = -((a.x + t * (b.x - a.x) - p.x) * ahead.x + (a.y + t * (b.y - a.y) - p.y) * ahead.y);
        if (behind > 0.0)
            best = fmin(best, behind + beyond);
    }
    return best < 1500.0 ? best : 0.0;
}

static int on_taxiway(const net *g, xy p)
{
    uint32_t k;
    for (k = 0; k + 1u < g->np; k++)
        if (g->apt->s[g->surf[k]].kind == SBX_TAXIWAY && k + 1u < g->first[g->surf[k] + 1] && seg_dist(p, g->p[k], g->p[k + 1u], NULL) < 4.0)
            return 1;
    return 0;
}

/* Every stand of the manual's airport, from two runways: along the taxiways, one turn, and straight in. */
static void test_into_stands(void)
{
    static const struct {
        const char *type;
        double more;         /* feet off the taxiways, more than that line */
        unsigned far, over;  /* so many ways are longer all the same, or come over another stand */
    } fly[] = {{"C172", 150.0, 0, 45}, {"A320", 150.0, 0, 20}, {"B77W", 150.0, 30, 25}};
    static const char *const from[] = {"28R", "34"};
    char *file, err[400];
    size_t n, i, k, r;
    sbx_apt a;
    sbx_issues is;
    net g;
    file = t_read_file("docs/examples/sweatbox/EIDW.airport.json", &n);
    T_ASSERT(file != NULL);
    if (file == NULL)
        return;
    sbx_issues_init(&is);
    T_EQ_INT(sbx_airport_read(slice_make(file, n), &a, &is, NULL), 0);
    T_EQ_INT(net_make(&g, &a), 0);
    T_CASE("the last stretch into every stand");
    for (k = 0; k < sizeof fly / sizeof fly[0]; k++) {
        unsigned ways = 0, led = 0, far = 0, over = 0;
        double off_all = 0.0, line_all = 0.0;
        for (r = 0; r < 2; r++)
            for (i = 0; i < a.ns; i++) {
                const rw_exit *e;
                rwview rv;
                wayreq q;
                long work = WAY_WORK_MAX;
                way *w;
                waypt end;
                size_t wi = 0, j;
                double s, line, near = 1e9, turned = 0.0;
                xy at;
                if (a.s[i].kind != SBX_PARKING || !a.s[i].have_heading)
                    continue;
                T_EQ_INT(rw_find(&g, from[r], &rv), 0);
                j = net_exits(&g, &rv, &e);
                e += j / 2u;
                memset(&q, 0, sizeof q);
                q.kind = W_TAXI;
                q.surf = e->surf;
                q.rw_surf = q.rw_end = -1;
                q.from.p = g.p[e->step > 0 ? e->point + 1u : e->point - 1u];
                q.from.h = xy_bearing(g.p[e->point], q.from.p);
                snprintf(q.type, sizeof q.type, "%s", fly[k].type);
                snprintf(q.path, sizeof q.path, "@%s", a.s[i].name);
                w = way_plan(&g, &q, &work, TEXT_ENGLISH, err, sizeof err);
                t_checks++;
                if (w == NULL) {
                    t_fail(__FILE__, __LINE__, "%s to %s: %s", fly[k].type, a.s[i].name, err);
                    continue;
                }
                ways++;
                at = g.p[g.first[i]];
                way_at(w, w->len, &wi, &end);
                t_checks++;
                if (sbx_xy_dist(end.p, at) > 1.0 || fabs(sbx_angle(end.h, a.s[i].heading)) > 1.0)
                    t_fail(__FILE__, __LINE__, "%s to %s: ends %.0f ft beside it, heading %.0f", fly[k].type, a.s[i].name, sbx_xy_dist(end.p, at), end.h);
                for (s = w->len; s > 0.0 && !on_taxiway(&g, way_xy(w, s, &wi)); s -= 5.0) {}
                line = line_in(&g, (int)i);
                if (line > 0.0) {
                    led++;
                    off_all += w->len - s;
                    line_all += line;
                    far += w->len - s > line + fly[k].more;
                }
                for (; s < w->len; s += 5.0) {
                    waypt p, before = end;
                    way_at(w, fmax(s - 5.0, 0.0), &wi, &before);
                    way_at(w, s, &wi, &p);
                    turned += fabs(sbx_angle(before.h, p.h));
                    for (j = 0; j < a.ns; j++) /* those that are not the same place */
                        if (a.s[j].kind == SBX_PARKING && sbx_xy_dist(g.p[g.first[j]], at) > (fly[k].type[0] == 'C' ? 65.0 : 112.0))
                            near = fmin(near, sbx_xy_dist(p.p, g.p[g.first[j]]));
                }
                over += near < 50.0;
                t_checks++;
                if (turned > 300.0)
                    t_fail(__FILE__, __LINE__, "%s to %s: turns by %.0f degrees", fly[k].type, a.s[i].name, turned);
                way_drop(w);
            }
        t_checks += 4;
        if (ways < 300u || led < 300u)
            t_fail(__FILE__, __LINE__, "%s: only %u ways, %u with a line", fly[k].type, ways, led);
        if (far > fly[k].far || over > fly[k].over)
            t_fail(__FILE__, __LINE__, "%s: %u of %u ways are far around, %u over other stands", fly[k].type, far, ways, over);
        if (off_all > 1.1 * line_all)
            t_fail(__FILE__, __LINE__, "%s: %.0f ft off the taxiways, the lines are %.0f ft", fly[k].type, off_all / led, line_all / led);
    }
    net_free(&g);
    sbx_apt_free(&a);
    sbx_issues_free(&is);
    free(file);
}

/* A session saved by a server whose ways were a little different: what taxies goes on by the same instruction. */
static void test_older_save(void)
{
    sbx_sim *s = play_start(5), *t;
    uint32_t id = play_add(s, "i l j @103 A320"), b;
    buf saved;
    char err[200];
    size_t i, changed = 0;
    T_CASE("a saved way that is another one now");
    OK(id, "taxi @ga3");
    UNTIL(id, SBX_ST_TAXI, 5);
    play_run(s, 100);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_TAXI);
    b = play_add(s, "v s p @GA1 C172");
    OK(b, "taxi g1 m");
    play_run(s, 20);
    OK(b, "hold");
    play_run(s, 5);
    memset(&saved, 0, sizeof saved);
    buf_init(&saved, 4u << 20);
    T_EQ_INT(sbx_sim_save(s, &saved), 0);
    for (i = 0; i + 24u < saved.len; i++)
        if (memcmp(saved.p + i, "way.len=", 8) == 0) {
            saved.p[i + 12u] = saved.p[i + 12u] == '0' ? '1' : '0';
            changed++;
        }
    T_EQ_INT(changed, 2);
    t = play_start(6);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&saved), err, sizeof err), 0);
    sbx_sim_set_paused(t, 0);
    T_EQ_INT(play_at(t, id)->st, SBX_ST_TAXI);
    T_ASSERT(sim_get(t, id)->way != NULL && sim_get(t, id)->way->park >= 0);
    T_ASSERT(sbx_xy_dist(sim_get(t, id)->p, sim_get(s, id)->p) < 0.1);
    T_EQ_INT(play_at(t, b)->st, SBX_ST_HOLD);
    sbx_check_init(&play_check);
    play_run(t, 30);
    T_EQ_INT(play_at(t, b)->st, SBX_ST_HOLD);
    T_EQ_INT(play_cmd(t, b, "res"), 0);
    play_run(t, 10);
    T_EQ_INT(play_at(t, b)->st, SBX_ST_TAXI);
    sbx_sim_free(t);
    /* ... and with 262 kt, which only a damaged file says: it can stop at the end of that way all the same */
    for (i = changed = 0; i + 24u < saved.len && changed == 0; i++)
        if (memcmp(saved.p + i, " gs=", 4) == 0) {
            memcpy(saved.p + i + 4u, "4070600000000000", 16);
            changed++;
        }
    T_EQ_INT(changed, 1);
    t = play_start(6);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&saved), err, sizeof err), 0);
    T_ASSERT(play_at(t, id)->gs_kt > 60.0);
    sbx_sim_set_paused(t, 0);
    for (i = 0; i < 40; i++) {
        sbx_sim *u = play_start(7);
        buf x, y;
        int k;
        for (k = 0; k < 10; k++)
            sbx_sim_step(t);
        buf_init(&x, 4u << 20);
        buf_init(&y, 4u << 20);
        T_EQ_INT(sbx_sim_save(t, &x), 0);
        T_EQ_INT(sbx_sim_load(u, buf_slice(&x), err, sizeof err), 0);
        T_EQ_INT(sbx_sim_save(u, &y), 0);
        t_checks++;
        if (x.len != y.len || memcmp(x.p, y.p, x.len) != 0)
            t_fail(__FILE__, __LINE__, "after %u s \"%s\" is \"%s\" when it is opened", 2u * (unsigned)(i + 1u), sbx_sim_at(t, 0)->status, sbx_sim_at(u, 0)->status);
        buf_free(&x);
        buf_free(&y);
        sbx_sim_free(u);
    }
    sbx_sim_free(t);
    sbx_sim_free(s);
    buf_free(&saved);
}

/* ---- off the runway ----------------------------------------------------------- */

static int the_manuals(sbx_apt *a)
{
    size_t n;
    char *file = t_read_file("docs/examples/sweatbox/EIDW.airport.json", &n);
    sbx_issues is;
    int rc;
    T_ASSERT(file != NULL);
    if (file == NULL)
        return 0;
    sbx_issues_init(&is);
    rc = sbx_airport_read(slice_make(file, n), a, &is, NULL);
    T_EQ_INT(rc, 0);
    sbx_issues_free(&is);
    free(file);
    return rc == 0;
}

/* Until it is parked: what it has to hold short of, it may cross. */
static void to_the_stand(sbx_sim *s, uint32_t id, const char *stand, int line)
{
    int i;
    for (i = 0; i < 5 * 2400 && play_at(s, id)->st != SBX_ST_PARKED; i++) {
        if (play_at(s, id)->st == SBX_ST_HOLD_SHORT)
            OK(id, "res");
        play_step(s);
    }
    t_checks++;
    if (play_at(s, id)->st != SBX_ST_PARKED || strcmp(play_at(s, id)->on, stand) != 0)
        t_fail(__FILE__, line, "not at %s, but \"%s\", \"%s\"", stand, play_at(s, id)->status, play_at(s, id)->todo);
}

/* Whatever it is told and when, it slows down before it turns off (sbx_check.c looks at every step), and gets there. */
static void test_told_on_the_roll(void)
{
    static const struct { const char *add; double secs; } land[] = {
        {"i h j 34 2 B77W", 0.2}, {"i h j 34 2 B77W", 3.0}, {"i h j 16 2 B77W", 0.2}, {"i h j 16 2 B77W", 3.0},
        {"i l j 28R 2 A320", 0.2}, {"i l j 34 2 B738", 0.2},
    };
    sbx_apt a;
    size_t i, k;
    if (!the_manuals(&a))
        return;
    T_CASE("told on the landing roll where to taxi: no faster off the runway than the turn allows");
    for (i = 0; i < sizeof land / sizeof land[0]; i++) {
        sbx_sim *l = play_start_on(&a, 7);
        uint32_t id = play_add(l, land[i].add);
        buf saved;
        memset(&saved, 0, sizeof saved);
        buf_init(&saved, 16u << 20);
        t_checks++;
        if (!play_until(l, id, SBX_ST_LANDING, 300))
            t_fail(__FILE__, __LINE__, "%s: no landing", land[i].add);
        play_run(l, land[i].secs);
        T_EQ_INT(sbx_sim_save(l, &saved), 0);
        for (k = i; k < a.ns; k += 9) {
            sbx_sim *s;
            char line[40], err[200];
            int q;
            if (a.s[k].kind != SBX_PARKING)
                continue;
            s = play_start_on(&a, 7);
            T_EQ_INT(sbx_sim_load(s, buf_slice(&saved), err, sizeof err), 0);
            sbx_sim_set_paused(s, 0);
            sbx_check_init(&play_check);
            snprintf(line, sizeof line, "taxi @%s", a.s[k].name);
            OK(id, line);
            for (q = 0; q < 5 * 200 && play_at(s, id)->st != SBX_ST_TAXI && play_at(s, id)->st != SBX_ST_HOLD_SHORT; q++)
                play_step(s);
            t_checks++;
            if (q == 5 * 200 || play_check.bad > 0)
                t_fail(__FILE__, __LINE__, "%s, after %.1f s \"%s\": %s %s", land[i].add, land[i].secs, line, play_at(s, id)->status, play_check.first);
            sbx_sim_free(s);
        }
        buf_free(&saved);
        sbx_sim_free(l);
    }
    sbx_apt_free(&a);
}

/* The last taxi instruction that was answered with success is the one that it follows. */
static void test_last_one_counts(void)
{
    static const struct {
        const char *add;
        struct { double after; const char *line; } told[3]; /* seconds after the one before, the first after the touchdown */
        const char *stand;
    } t[] = {
        {"i l j 28R 2 A320", {{13.0, "taxi n6 fo @200t"}, {2.0, "taxi @205l"}}, "205L"},
        {"i l j 28R 2 A320", {{0.4, "taxi n6 m @311l"}, {3.0, "taxi @106"}, {4.0, "taxi n7 @200c"}}, "200C"},
        {"i l j 28R 2 A320", {{0.0, "taxi @311l"}, {0.2, "taxi @106"}, {0.2, "taxi @311r"}}, "311R"},
        {"i l j 28R 2 A320", {{5.0, "taxi @311l"}, {60.0, "taxi @106"}, {5.0, "taxi @200c"}}, "200C"},      /* as it turns off */
        {"i l j 28R 2 A320", {{0.4, "taxi n6 m @311l"}, {70.0, "taxi @106"}, {6.0, "taxi n fo @200c"}}, "200C"},
        {"i l j 28R 2 A320", {{0.4, "taxi n6 m @311l"}, {92.0, "taxi @106"}, {100.0, "taxi @200c"}}, "200C"}, /* on the taxiway */
        {"i h j 34 2 B77W", {{0.2, "taxi @313l"}, {3.0, "taxi @311l"}, {25.0, "taxi @106"}}, "106"},
        {"i h j 34 2 B77W", {{20.0, "taxi @313l"}, {15.0, "taxi @311l"}}, "311L"},
        {"i l t 10R 2 AT76", {{0.4, "exit s1"}, {0.0, "taxi @200c"}, {30.0, "taxi @311l"}}, "311L"},
    };
    sbx_apt a;
    size_t i, k;
    if (!the_manuals(&a))
        return;
    T_CASE("one taxi instruction after the other");
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        sbx_sim *s = play_start_on(&a, 7);
        uint32_t id = play_add(s, t[i].add);
        OK(0, "autodel off");
        UNTIL(id, SBX_ST_LANDING, 300);
        for (k = 0; k < 3 && t[i].told[k].line != NULL; k++) {
            play_run(s, t[i].told[k].after);
            OK(id, t[i].told[k].line);
        }
        to_the_stand(s, id, t[i].stand, (int)i);
        sbx_sim_free(s);
    }
    sbx_apt_free(&a);
}

/* Off the runway and on to the stand: how slow it gets before it taxies. */
static double slowest(sbx_sim *s, uint32_t id)
{
    double v = 1e9;
    int i;
    for (i = 0; i < 5 * 200 && play_at(s, id)->st != SBX_ST_TAXI; i++) {
        play_step(s);
        v = fmin(v, play_at(s, id)->gs_kt);
    }
    T_EQ_INT(play_at(s, id)->st, SBX_ST_TAXI);
    return v;
}

static void test_exit_and_taxi(void)
{
    static const char *const path[] = {"taxi @311l", "taxi m", "taxi m n fo @311l"};
    static sbx_way w;
    sbx_apt a;
    sbx_sim *s;
    uint32_t id;
    size_t i;
    if (!the_manuals(&a))
        return;
    s = play_start_on(&a, 11);
    for (i = 0; i < 2 * sizeof path / sizeof path[0]; i++) {
        T_CASE("exit and taxi: it goes on without a stop");
        id = play_add(s, "i l j 28R 4 A320");
        if (i >= 3)
            UNTIL(id, SBX_ST_LANDING, 300);
        OK(id, "exit n6");
        T_EQ_STR(play_at(s, id)->todo, play_text("%s, %s", TE(sweatbox_todo_full_stop), play_text(TE(sweatbox_remark_exit_at), "N6")));
        OK(id, path[i % 3]);
        T_EQ_STR(play_at(s, id)->todo, play_text("%s, %s, %s", TE(sweatbox_todo_full_stop), play_text(TE(sweatbox_remark_exit_at), "N6"),
                                                 play_text(TE(sweatbox_remark_then_taxi), path[i % 3] + 5)));
        UNTIL(id, SBX_ST_LANDING, 300);
        play_run(s, 15);
        T_EQ_STR(play_at(s, id)->todo, play_text("%s, %s", play_text(TE(sweatbox_todo_exiting), "N6"),
                                                 play_text(TE(sweatbox_remark_then_taxi), path[i % 3] + 5)));
        play_heard[0] = '\0';
        T_ASSERT(slowest(s, id) > 3.0);
        T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_clear_on), "28R", "N6")));
        OK(id, "del");
    }

    T_CASE("a way off beyond the runway that it holds short of: it holds there first");
    for (i = 0; i < 2; i++) {
        id = play_add(s, "v s p 28R 4 C172");
        OK(id, "lahso 16");
        if (i == 1)
            UNTIL(id, SBX_ST_LANDING, 300);
        OK(id, "taxi n6 m");
        UNTIL(id, SBX_ST_STOPPED, 300);
        T_EQ_STR(play_at(s, id)->hold_short, "34");
        T_ASSERT(sim_get(s, id)->pend[0] != '\0');
        OK(id, "res");
        play_heard[0] = '\0';
        (void)slowest(s, id);
        T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_clear_on), "28R", "N6")));
        OK(id, "del");
    }

    T_CASE("no way off ahead: it turns round, and is clear where it is off the runway");
    id = play_add(s, "i h j 28L 2 B77W");
    UNTIL(id, SBX_ST_LANDING, 300);
    play_heard[0] = '\0';
    UNTIL(id, SBX_ST_CLEAR, 500);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_clear_on), "28L", "S4")));
    {
        const ac *c = (const ac *)(const void *)play_at(s, id);
        rwview rv;
        T_EQ_INT(rw_find(&s->f->g, "28L", &rv), 0);
        T_ASSERT(fabs(rw_w(&rv, c->p)) > 200.0);
    }
    OK(id, "del");

    T_CASE("to the middle of a taxiway, and to its end");
    id = play_add(s, "i l j @311L A320");
    OK(id, "taxi f1 e1 53.42122/-6.24813");
    play_heard[0] = '\0';
    UNTIL(id, SBX_ST_HOLD, 900);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_on), "E1")));
    OK(id, "taxi e1");
    UNTIL(id, SBX_ST_TAXI, 5);
    UNTIL(id, SBX_ST_HOLD, 900);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_end), "E1")));
    OK(id, "del");

    T_CASE("to a point far behind the stand: back no further than it has to be");
    id = play_add(s, "i l j @311L A320");
    OK(id, "taxi 53.43327/-6.26055 cross 16");
    T_EQ_INT(sbx_sim_way(s, id, &w), 1);
    T_ASSERT(w.length_ft > 4000.0 && w.back > 0);
    T_ASSERT(sim_get(s, id)->way->back > 100.0 && sim_get(s, id)->way->back < 300.0);
    play_heard[0] = '\0';
    UNTIL(id, SBX_ST_HOLD, 600);
    T_ASSERT(away(s, id, 53.43327, -6.26055) < 8.0);
    sbx_sim_free(s);

    T_CASE("a route shown for an aircraft on the landing roll");
    {
        const sbx_surface *rw = &a.s[sbx_apt_find(&a, SBX_RUNWAY, "28R", NULL)];
        sbx_route_ac who;
        sbx_route r;
        char err[200];
        memset(&who, 0, sizeof who);
        who.from = rw->pt[rw->npt - 1u];
        who.hdg_true = 275.3;
        who.gs_kt = 120.0;
        who.type = "A320";
        who.on = "28R";
        T_EQ_INT(sbx_route_plan(&a, who.from, &who, 0, "n2 m", &r, TEXT_ENGLISH, err, sizeof err), 0);
        sbx_route_free(&r);
        who.landing = 1;
        T_EQ_INT(sbx_route_plan(&a, who.from, &who, 0, "n2 m", &r, TEXT_ENGLISH, err, sizeof err), -1);
        T_EQ_STR(err, play_text(TE(sweatbox_route_behind), "N2"));
        T_EQ_INT(sbx_route_plan(&a, who.from, &who, 0, "n6 m", &r, TEXT_ENGLISH, err, sizeof err), 0);
        sbx_route_free(&r);
    }
    sbx_apt_free(&a);
}

/* On its way off the runway it is on a taxiway, and has landed still: the way that is shown is the way it takes. */
static void test_shown_off_the_runway(void)
{
    static const char *const ADD[] = {"i h j 16 2 b77w", "i l j 16 2 a320", "i l t 28l 2 at76", "i h j 10r 2 b77w"};
    static const char *const TO[] = {"@617L", "@L3", "@401R", "@133L", "s", "28R", "10R"};
    size_t i, k;
    sbx_apt a;
    T_CASE("a route shown for an aircraft on its way off the runway");
    play_manual_airport(&a);
    for (i = 0; i < sizeof ADD / sizeof ADD[0]; i++)
        for (k = 0; k < sizeof TO / sizeof TO[0]; k++) {
            sbx_sim *s = play_start_on(&a, 271);
            uint32_t id = play_add(s, ADD[i]);
            char line[40], err[200], active[64];
            const sbx_ac *c;
            sbx_route_ac who;
            sbx_route r;
            int rc;
            UNTIL(id, SBX_ST_CLEARING, 400);
            c = play_at(s, id);
            memset(&who, 0, sizeof who);
            who.from = c->pos;
            who.hdg_true = c->hdg;
            who.gs_kt = c->gs_kt;
            who.type = c->type;
            who.on = c->on;
            who.landing = 1;
            who.active = active; /* without it a runway on the way may be named by its other end */
            (void)sbx_sim_active(s, "", active, sizeof active);
            rc = sbx_route_plan(&a, who.from, &who, 0, TO[k], &r, TEXT_ENGLISH, err, sizeof err);
            snprintf(line, sizeof line, "taxi %s", TO[k]);
            t_checks++;
            if (rc != 0)
                t_fail(__FILE__, __LINE__, "%s, \"%s\": %s", ADD[i], line, err);
            else {
                OK(id, line);
                c = play_at(s, id); /* a way off that goes on later: from where it will be clear */
                if (((const ac *)(const void *)c)->way->req.kind == W_TAXI && strcmp(c->todo, r.todo) != 0)
                    t_fail(__FILE__, __LINE__, "%s, \"%s\": shown \"%s\", taxied \"%s\"", ADD[i], line, r.todo, c->todo);
                sbx_route_free(&r);
            }
            sbx_sim_free(s);
        }
    sbx_apt_free(&a);
}

/* Feet from the middle of the nearest taxiway or runway; runway: of the nearest runway. */
static double from_middle(const net *g, xy p, int runway)
{
    double best = 1e9;
    size_t i, k;
    for (i = 0; i < g->apt->ns; i++)
        if (g->apt->s[i].kind == SBX_RUNWAY || (!runway && g->apt->s[i].kind == SBX_TAXIWAY))
            for (k = g->first[i]; k + 1u < g->first[i + 1]; k++)
                best = fmin(best, seg_dist(p, g->p[k], g->p[k + 1u], NULL));
    return best;
}

/* Feet from p to that line. */
static double from_line(const net *g, const sbx_way *w, sbx_pt p)
{
    double best = 1e9;
    size_t i;
    for (i = 0; i + 1u < w->npt; i++)
        best = fmin(best, seg_dist(sbx_to_xy(&g->pl, p), sbx_to_xy(&g->pl, w->pt[i]), sbx_to_xy(&g->pl, w->pt[i + 1u]), NULL));
    return best;
}

/* From `taxi` until it is there: the way it is on, or the one for after that, leads to the stand; and it drives where that was drawn. */
static void test_told_is_shown(void)
{
    static const struct {
        const char *add, *first; /* told at once */
        int st;                  /* told where to taxi so many seconds after it is in that state */
        double secs;
        const char *taxi;
        double beside;           /* feet that it drives beside what was drawn when it was told */
    } t[] = {
        {"i l j @311L A320", "push", SBX_ST_TAXI, 0.0, "taxi @200c", 3.0},
        {"i l j @311L A320", "push", SBX_ST_TAXI, 30.0, "taxi @200c", 3.0},
        {"i l j 28R 4 A320", NULL, SBX_ST_FINAL, 0.0, "taxi @311l", 3.0},
        {"i l j 28R 4 A320", NULL, SBX_ST_FINAL, 0.0, "taxi n6 m @311l", 3.0},
        {"i l j 28R 4 A320", "exit n6", SBX_ST_FINAL, 0.0, "taxi @311l", 3.0},
        {"i h j 34 2 B77W", NULL, SBX_ST_LANDING, 0.2, "taxi @313l", 15.0},
        {"i h j 16 2 B77W", NULL, SBX_ST_LANDING, 3.0, "taxi @311l", 60.0},
        {"i l t 10R 2 AT76", "exit s1", SBX_ST_LANDING, 3.0, "taxi @200c", 3.0},
        {"v s p 28R 4 C172", "lahso 16", SBX_ST_LANDING, 3.0, "taxi n6 m @311l", 3.0},
        {"i l j 28R 2 A320", NULL, SBX_ST_CLEARING, 0.0, "taxi @200c", 3.0},
        {"i l j 28R 2 A320", NULL, SBX_ST_CLEARING, 6.0, "taxi @106", 3.0},
    };
    static sbx_way w, then, drawn, off;
    sbx_apt a;
    size_t i;
    if (!the_manuals(&a))
        return;
    T_CASE("the way it was told is there from then on, and is the one it takes");
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        sbx_sim *s = play_start_on(&a, 7);
        uint32_t id = play_add(s, t[i].add);
        int stand = sbx_apt_find(&a, SBX_PARKING, strchr(t[i].taxi, '@') + 1, NULL), none = 0, wrong = 0, q, behind;
        double worst = 0.0;
        buf saved;
        char err[200];
        OK(0, "autodel off");
        if (t[i].first != NULL)
            OK(id, t[i].first);
        UNTIL(id, t[i].st, 300);
        play_run(s, t[i].secs);
        OK(id, t[i].taxi);
        behind = play_at(s, id)->then != 0;
        T_ASSERT(sbx_sim_then(s, id, &drawn) == behind);
        if (sbx_sim_way(s, id, &off) == 0)
            off.npt = 0;
        T_ASSERT(behind || off.npt > 1);
        for (q = 0; q < 5 * 900 && play_at(s, id)->st != SBX_ST_PARKED; q++) {
            const sbx_ac *c = play_at(s, id);
            int now = sbx_sim_way(s, id, &w), next = sbx_sim_then(s, id, &then);
            wrong += now != (c->way != 0) || next != (c->then != 0) || (now && w.no != c->way) || (next && then.no != c->then);
            none += !(now && sbx_dist_ft(w.pt[w.npt - 1u], a.s[stand].pt[0]) < 100.0) &&
                    !(next && sbx_dist_ft(then.pt[then.npt - 1u], a.s[stand].pt[0]) < 100.0);
            if (now && !next && c->way_ft < w.length_ft && c->gs_kt > 0.5 && c->st != SBX_ST_LANDING)
                worst = fmax(worst, fmin(from_line(&s->f->g, &off, c->pos), behind ? from_line(&s->f->g, &drawn, c->pos) : 1e9));
            if (q == 20) { /* the same from a file, before anything has moved there */
                sbx_sim *b = play_start_on(&a, 7);
                buf_init(&saved, 16u << 20);
                T_EQ_INT(sbx_sim_save(s, &saved), 0);
                T_EQ_INT(sbx_sim_load(b, buf_slice(&saved), err, sizeof err), 0);
                T_ASSERT((play_at(b, id)->way != 0) == now && (play_at(b, id)->then != 0) == next);
                buf_free(&saved);
                sbx_sim_free(b);
            }
            if (c->st == SBX_ST_HOLD_SHORT)
                OK(id, "res");
            play_step(s);
        }
        t_checks++;
        if (none > 0 || wrong > 0 || worst > t[i].beside || play_at(s, id)->st != SBX_ST_PARKED)
            t_fail(__FILE__, __LINE__, "%s, \"%s\": missing in %d steps, wrong in %d, %.0f ft beside what was drawn, at last %s", t[i].add,
                   t[i].taxi, none, wrong, worst, play_at(s, id)->status);
        sbx_sim_free(s);
    }
    sbx_apt_free(&a);
}

/* However it stands or rolls on a taxiway, and wherever it is to go: it leaves the pavement by no more than a half turn takes. */
static void test_on_the_pavement(void)
{
    static const char *const TYPES[] = {"B77W", "A320", "AT76", "C172"};
    enum { WAYS = 700 };
    unsigned r = 5, ways = 0, off = 0, i;
    sbx_apt a;
    sbx_sim *s;
    T_CASE("a way over the grass, when there is one on the taxiways");
    play_manual_airport(&a);
    s = play_start_on(&a, 3);
    for (i = 0; i < WAYS; i++) {
        const net *g = &s->f->g;
        const sbx_type *t = sbx_type_find(TYPES[i % 4u]);
        double worst = 0.0, need, d;
        long work = WAY_WORK_MAX;
        size_t k, wi = 0;
        int to, turns = 0;
        char err[400];
        wayreq q;
        way *w;
        memset(&q, 0, sizeof q);
        q.kind = W_TAXI;
        q.rw_surf = q.rw_end = -1;
        snprintf(q.type, sizeof q.type, "%s", t->icao);
        do {
            r = r * 1664525u + 1013904223u;
            q.surf = (int)((r >> 8) % a.ns);
            k = g->first[q.surf] + (r >> 20) % (g->first[q.surf + 1] - g->first[q.surf]);
        } while (a.s[q.surf].kind != SBX_TAXIWAY || k + 1u >= g->first[q.surf + 1] || from_middle(g, g->p[k], 1) < 350.0);
        q.from.p = g->p[k];
        q.from.h = xy_bearing(g->p[k], g->p[k + 1u]) + (i & 4u ? 180.0 : 0.0);
        q.from.h = sbx_norm360(q.from.h);
        q.v = i & 8u ? t->taxi_kt * KT : 0.0;
        do {
            r = r * 1664525u + 1013904223u;
            to = (int)((r >> 8) % a.ns);
        } while (a.s[to].kind != SBX_PARKING);
        snprintf(q.path, sizeof q.path, "@%s", a.s[to].name);
        w = way_plan(g, &q, &work, TEXT_ENGLISH, err, sizeof err);
        T_ASSERT(w != NULL);
        if (w == NULL)
            continue;
        ways++;
        for (k = 0; k + 1u < w->n && w->p[k].s < 1200.0; k++)
            turns |= fabs(sbx_angle(q.from.h, w->p[k].h)) > 100.0;
        for (d = 0.0; d < w->len - 700.0; d += 20.0) /* the last piece, onto the stand, apart */
            worst = fmax(worst, from_middle(g, way_xy(w, d, &wi), 0));
        need = 37.5 + 50.0 + (turns ? fmax(0.0, 2.0 * turn_radius_ft(t) - 37.5) : 0.0);
        off += worst > need;
        way_drop(w);
    }
    t_checks++;
    if (off > ways / 50u) /* it was one in nine */
        t_fail(__FILE__, __LINE__, "%u of %u ways leave the pavement", off, ways);

    T_CASE("nobody turns round on a runway that it was to hold short of");
    {
        const sbx_surface *rw = &a.s[sbx_apt_find(&a, SBX_RUNWAY, "16", NULL)];
        uint32_t id = play_add(s, "i h j @205T b77w");
        double u;
        size_t wi = 0;
        const ac *c;
        OK(id, "taxi 10L");
        UNTIL(id, SBX_ST_HOLD_SHORT, 900);
        OK(id, "taxi n fo");
        c = (const ac *)(const void *)play_at(s, id);
        T_ASSERT(c->way != NULL && from_middle(&s->f->g, c->p, 1) < 500.0);
        for (u = 0.0; u < c->way->len; u += 10.0)
            T_ASSERT(from_middle(&s->f->g, way_xy(c->way, u, &wi), 1) > rw->width_ft / 2.0 + 20.0);
    }

    T_CASE("a small aircraft goes round its tightest turns as fast as people can stand it");
    {
        static const char *const FROM[] = {"411R", "317", "619L"};
        int k;
        for (i = 0; i < 3; i++) { /* the most that anything turns: sbx_check.c, after every step */
            char add[40];
            uint32_t id;
            snprintf(add, sizeof add, "v s p @%s c172", FROM[i]);
            id = play_add(s, add);
            OK(id, "taxi @408L");
            for (k = 0; k < 5 * 1500 && play_at(s, id)->st != SBX_ST_PARKED; k++, play_step(s))
                if (play_at(s, id)->st == SBX_ST_HOLD_SHORT)
                    OK(id, "res");
            T_EQ_INT(play_at(s, id)->st, SBX_ST_PARKED);
            OK(id, "del");
        }
    }
    sbx_sim_free(s);
    sbx_apt_free(&a);
}

static void test_shortened(void)
{
    char out[24];
    sbx_sim *s;
    uint32_t id;
    size_t n;
    const char *t;
    T_CASE("a line that is too long for its place");
    sbxt_fit(out, sizeof out, "Taxi via A B C");
    T_EQ_STR(out, "Taxi via A B C");
    sbxt_fit(out, sizeof out, "Taxi via A B C D EXIT11"); /* 23: that has room */
    T_EQ_STR(out, "Taxi via A B C D EXIT11");
    sbxt_fit(out, sizeof out, "Taxi via A B C D EXIT11 F"); /* never a part of a name */
    T_EQ_STR(out, "Taxi via A B C D " SBXT_MORE);
    sbxt_fit(out, sizeof out, "Taxi to 28L via A, hold short 16");
    T_EQ_STR(out, "Taxi to 28L via A " SBXT_MORE);
    s = play_start(7);
    id = play_add(s, "i l j @GA1 a320");
    OK(id, "taxi 53.4230/-6.2700 53.4236/-6.2750 53.4230/-6.2700 53.4236/-6.2750 53.4230/-6.2700 53.4236/-6.2750 f b 28l");
    t = play_at(s, id)->todo;
    n = strlen(t);
    T_ASSERT(n > 0 && n < sizeof play_at(s, id)->todo && t[n - 1u] != ' ' && t[n - 1u] != ',');
    sbx_sim_free(s);
}

/* ---- how fast each pilot taxies ---- */

#define PILOTS 24

/* How long it takes from the gate to 28L, s, and the fastest and slowest it was on the long straight, kt. */
static double taxied(sbx_sim *s, uint32_t id, double *most)
{
    uint32_t from = s->st.ms;
    *most = 0.0;
    PLAY_WHILE(play_at(s, id)->st != SBX_ST_HOLD_SHORT, 1500) {
        play_step(s);
        *most = fmax(*most, play_at(s, id)->gs_kt);
    }
    return (s->st.ms - from) / 1000.0;
}

static void test_pace(void)
{
    sbx_sim *s = play_start(18), *t;
    uint32_t id = play_add(s, "i l j @103 B738"), at, i, near = 0, pilot;
    double usual = sim_get(s, id)->t->taxi_kt, sum = 0.0, none, most, took[PILOTS], x, was;
    buf saved;
    char err[200];
    int went;
    T_CASE("the pace of a pilot: 0.93 to 1.06 of the usual speed, most within 4 %, and a knot in half a minute at most");
    for (i = 0; i < 4000; i++) {
        ac one = *sim_get(s, id);
        double pace;
        one.pilot = (i + 1u) * 2654435761u | 1u;
        pace = ground_pace(&one);
        T_ASSERT(pace >= 0.93 && pace <= 1.06);
        near += fabs(pace - 1.0) <= 0.04;
        sum += pace;
        if (i % 16u != 0)
            continue;
        at = s->st.ms;
        for (; s->st.ms < at + 260000u; s->st.ms += 1000u) {
            double v = ground_taxi_kt(s, &one), then, soon;
            s->st.ms += 200u;
            soon = ground_taxi_kt(s, &one);
            s->st.ms += 29800u;
            then = ground_taxi_kt(s, &one);
            s->st.ms -= 30000u;
            T_ASSERT(fabs(v - usual * pace) <= 0.5001 && fabs(then - v) <= 1.0 && fabs(soon - v) < 0.02);
        }
        s->st.ms = at;
    }
    T_ASSERT(near > 3200 && near < 3900);
    NEAR(sum / 4000.0, 1.0, 0.005);

    T_CASE("nobody is faster than told");
    for (i = 0; i < 2000; i++) {
        ac one = *sim_get(s, id);
        one.pilot = (i + 1u) * 2654435761u | 1u;
        one.taxi_kt = 5 + (int)(i % 36u);
        x = ground_taxi_kt(s, &one);
        T_ASSERT(x <= one.taxi_kt && x >= 0.93 * one.taxi_kt - 0.5);
    }

    T_CASE("the same way, each with a pace of their own");
    sim_get(s, id)->pilot = 0; /* as in a session that was saved before there was this: as it was */
    OK(id, "taxi b 28l cross 16");
    none = taxied(s, id, &most);
    NEAR(most, usual, 0.01);
    sbx_sim_free(s);
    for (sum = 0.0, x = 0.0, i = 0; i < PILOTS; i++) {
        s = play_start(100u + i);
        id = play_add(s, "i l j @103 B738");
        OK(id, "taxi b 28l cross 16");
        took[i] = taxied(s, id, &most);
        T_ASSERT(most <= usual * 1.06 + 0.5 && most >= usual * 0.93 - 0.5);
        T_ASSERT(took[i] > none * 0.92 && took[i] < none * 1.1);
        sum += took[i];
        x = fmax(x, fabs(took[i] - took[0]));
        sbx_sim_free(s);
    }
    NEAR(sum / PILOTS / none, 1.0, 0.03);
    T_ASSERT(x > 0.02 * none);

    T_CASE("the same again after going back, and in a saved session");
    s = play_start(7);
    id = play_add(s, "i l j @103 B738");
    OK(id, "taxi b 28l cross 16");
    play_run(s, 200.0);
    pilot = sim_get(s, id)->pilot;
    T_ASSERT(pilot != 0);
    buf_init(&saved, 4u << 20);
    T_EQ_INT(sbx_sim_save(s, &saved), 0);
    t = sbx_sim_new(&s->cfg);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&saved), err, sizeof err), 0);
    sbx_sim_set_paused(t, 0);
    at = play_add(s, "i l j @104 B738");
    T_ASSERT(sim_get(s, at)->pilot != 0 && sim_get(s, at)->pilot != pilot);
    x = sim_get(s, at)->pilot;
    play_run(s, 60.0);
    was = sim_get(s, id)->s;
    for (i = 0; i < 300; i++)
        sbx_sim_step(t);
    T_ASSERT(t->st.n == 1 && t->st.a[0].pilot == pilot && t->st.a[0].s == was);
    sbx_sim_free(t);
    buf_free(&saved);
    went = sbx_sim_rewind(s, 60);
    sbx_sim_set_paused(s, 0);
    sbx_check_init(&play_check);
    T_ASSERT(went >= 50 && went <= 70);
    if (s->st.n == 1) { /* the other one again, at the same time: the same pilot */
        at = play_add(s, "i l j @104 B738");
        T_ASSERT(sim_get(s, at)->pilot == (uint32_t)x);
    }
    play_run(s, went);
    T_ASSERT(sim_get(s, id)->pilot == pilot && sim_get(s, id)->s == was);
    sbx_sim_free(s);
}

void suite_sbx_taxi(void)
{
    test_on_the_pavement();
    test_shown_off_the_runway();
    test_told_is_shown();
    test_shortened();
    test_told_on_the_roll();
    test_last_one_counts();
    test_exit_and_taxi();
    test_older_save();
    test_manual();
    test_into_stands();
    test_push();
    test_push_everywhere();
    test_finds();
    test_two_runways();
    test_points();
    test_outline();
    test_many_points();
    test_pace();
}
