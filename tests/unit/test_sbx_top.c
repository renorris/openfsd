/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* How high a departure climbs by itself (sweatbox/fmstop.c), typed and flown at the invented airport of nav_world.h. Its departure
 * TOPA2T keeps 7000 or below at DB403; there it ends without a transition, with the transition LUMIX it ends at 14000, and with
 * TEVKA nothing is said. LUMI1A and BANO1B say nothing at all. */
#include <math.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/fms.h"
#include "sweatbox/native.h"

#define JETS 6000
#define PROPS 4000

static sbx_sim *world_at(uint64_t seed, int data)
{
    sbx_apt a;
    sbx_sim *s;
    T_EQ_INT(nav_world_apt(&a), 0);
    a.climb_jets_ft = JETS;
    a.climb_props_ft = PROPS;
    s = play_start_on(&a, seed);
    sbx_apt_free(&a);
    if (data) {
        const sbx_nav *n = nav_world();
        T_ASSERT(n != NULL);
        sbx_sim_set_nav(s, n, "world");
        sbx_nav_drop(n);
    }
    return s;
}

static sbx_sim *world(uint64_t seed) { return world_at(seed, 1); }

static double alt(const sbx_sim *s, uint32_t id) { return play_at(s, id)->alt_ft; }

/* On runway 28L with that route, and what it is told before. */
static uint32_t ready(sbx_sim *s, const char *what, const char *route)
{
    uint32_t id = play_add(s, play_text("%s rte %s", what, route));
    int i;
    OK(id, "taxi 28L");
    for (i = 0; i < 8 && strcmp(play_at(s, id)->hold_short, "28L") != 0; i++) {
        if (play_at(s, id)->st == SBX_ST_HOLD_SHORT)
            OK(id, "cross 16");
        play_run(s, 100.0);
    }
    T_EQ_STR(play_at(s, id)->hold_short, "28L");
    return id;
}

static double highest;
/* Flies so long: the highest it was. */
static double up_to(sbx_sim *s, uint32_t id, double secs)
{
    double t;
    for (t = 0.0, highest = 0.0; t < secs; t += 0.2) {
        play_step(s);
        highest = fmax(highest, alt(s, id));
    }
    return highest;
}

#define SAYS(id, line, want)                                                                                              \
    do {                                                                                                                  \
        OK((id), (line));                                                                                                 \
        t_checks++;                                                                                                       \
        if ((want)[0] != '\0' ? play_lines != 1 || !play_like(play_said, (want)) : play_lines != 0)                       \
            t_fail(__FILE__, __LINE__, "\"%s\": \"%s\" (%u lines), want \"%s\"", (line), play_said, play_lines, (want));  \
    } while (0)
#define TOP(id, ft, why)                                                                                                  \
    do {                                                                                                                  \
        t_checks++;                                                                                                       \
        if (fabs(play_at(s, (id))->sid_top - (ft)) > 0.5 || play_at(s, (id))->sid_top_by != (why))                        \
            t_fail(__FILE__, __LINE__, "its top is %.0f by %d, want %.0f by %d", play_at(s, (id))->sid_top,               \
                   play_at(s, (id))->sid_top_by, (double)(ft), (why));                                                    \
    } while (0)
#define ENDS_AT(id, ft)                                                                                                   \
    do {                                                                                                                  \
        t_checks++;                                                                                                       \
        if (fabs(alt(s, (id)) - (ft)) > 30.0 || highest > (ft) + 60.0)                                                    \
            t_fail(__FILE__, __LINE__, "it is at %.0f ft and was at %.0f, want %.0f", alt(s, (id)), highest, (double)(ft)); \
    } while (0)
#define CLIMBS(id, sid, ft)                                                                                               \
    T_EQ_STR(play_at(s, (id))->status, play_text("%s, %s", climbing(s, (id), (sid)), play_text(TE(sweatbox_remark_top), (ft))))
#define NO_TOP(id, sid) T_EQ_STR(play_at(s, (id))->status, climbing(s, (id), (sid)))

static const char *climbing(const sbx_sim *s, uint32_t id, const char *sid)
{
    static char z[80];
    text_snprintf(z, sizeof z, TE(sweatbox_status_climb_via), sid, play_at(s, id)->next);
    return z;
}

static void test_four(void)
{
    static const char *const JET = "i l j @S1 B738", *const PROP = "i s p @S1 C172";
    sbx_sim *s = world(3);
    uint32_t id;
    sbx_fms f;
    T_CASE("the airport's initial climb: its departure says nothing");
    id = ready(s, JET, "LUMI1A LUMIX");
    TOP(id, JETS, FTOP_AIRPORT);
    OK(id, "cto");
    play_run(s, 60.0);
    CLIMBS(id, "LUMI1A", JETS);
    up_to(s, id, 400.0);
    ENDS_AT(id, JETS);
    TOP(id, JETS, FTOP_AIRPORT);
    NO_TOP(id, "LUMI1A"); /* it is there */
    sbx_sim_delete_all(s);
    id = ready(s, PROP, "LUMI1A LUMIX");
    TOP(id, PROPS, FTOP_AIRPORT);
    OK(id, "cto");
    up_to(s, id, 600.0);
    ENDS_AT(id, PROPS);
    sbx_sim_delete_all(s);
    T_CASE("the path of the departure, for the transition that it has, and a limit on the way");
    id = ready(s, JET, "TOPA2T.LUMIX LUMIX");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.sid_trans, "LUMIX");
    TOP(id, 14000, FTOP_PATH);
    OK(id, "cto");
    play_run(s, 60.0);
    CLIMBS(id, "TOPA2T", 14000);
    {
        int i;
        double before = 0.0;
        for (i = 0; i < 5 * 600 && strcmp(play_at(s, id)->next, "LUMIX") != 0; i++) {
            before = fmax(before, alt(s, id));
            play_step(s);
        }
        T_EQ_STR(play_at(s, id)->next, "LUMIX");
        T_ASSERT(before > 6900.0 && before < 7060.0); /* 7000 or below at DB403 */
    }
    up_to(s, id, 900.0); /* past LUMIX, where the departure is over */
    ENDS_AT(id, 14000);
    TOP(id, 0, FTOP_NONE);
    sbx_sim_delete_all(s);
    id = ready(s, JET, "TOPA2T.TEVKA TEVKA");
    TOP(id, JETS, FTOP_AIRPORT);
    OK(id, "sid topa2t");
    T_EQ_INT(sbx_sim_fms(s, id, &f), 1);
    T_EQ_STR(f.sid, "TOPA2T");
    OK(id, "sid topa2t.lumix");
    TOP(id, 14000, FTOP_PATH);
    T_CASE("the one that was set comes before that");
    SAYS(0, "topalt topa 9000", play_text(TE(sweatbox_navcmd_top_set), "TOPA", 9000));
    TOP(id, 9000, FTOP_SET);
    OK(id, "cto");
    up_to(s, id, 700.0);
    ENDS_AT(id, 9000);
    sbx_sim_delete_all(s);
    id = ready(s, PROP, "TOPA2T.LUMIX LUMIX"); /* for all types */
    TOP(id, 9000, FTOP_SET);
    T_CASE("the altitude that it was given comes before all");
    OK(id, "cto");
    UNTIL(id, SBX_ST_TAKEOFF, 60);
    OK(id, "cm 5000");
    TOP(id, 5000, FTOP_TOLD);
    up_to(s, id, 700.0);
    ENDS_AT(id, 5000);
    TOP(id, 5000, FTOP_TOLD);
    sbx_sim_delete_all(s);
    id = ready(s, JET, "TOPA2T.LUMIX LUMIX");
    OK(id, "cvia 11000");
    TOP(id, 11000, FTOP_TOLD);
    OK(id, "cto");
    play_run(s, 60.0);
    NO_TOP(id, "TOPA2T");
    up_to(s, id, 800.0);
    ENDS_AT(id, 11000);
    sbx_sim_free(s);
}

static void test_told(void)
{
    static const char *const JET = "i l j @S1 B738";
    sbx_sim *s = world(4);
    uint32_t id, b;
    double at;
    OK(0, "topalt lumi1a 8000");
    T_CASE("nothing but an operator takes it higher");
    id = ready(s, JET, "LUMI1A LUMIX");
    OK(id, "cto");
    up_to(s, id, 120.0);
    OK(id, "fh 250");
    up_to(s, id, 300.0);
    ENDS_AT(id, 8000); /* also on a heading */
    OK(id, "rejoin");
    up_to(s, id, 300.0);
    ENDS_AT(id, 8000);
    TOP(id, 8000, FTOP_SET);
    SAYS(id, "climb via the sid", "");
    up_to(s, id, 60.0);
    ENDS_AT(id, 8000);
    T_CASE("another altitude: the status says nothing of the top any more");
    OK(id, "cm 9000");
    TOP(id, 9000, FTOP_TOLD);
    OK(0, "topalt lumi 10000"); /* not its business now */
    up_to(s, id, 200.0);
    ENDS_AT(id, 9000);
    OK(id, "cvia");
    TOP(id, 10000, FTOP_SET);
    play_run(s, 5.0);
    CLIMBS(id, "LUMI1A", 10000);
    up_to(s, id, 120.0);
    ENDS_AT(id, 10000);
    sbx_sim_delete_all(s);
    T_CASE("asfiled: everything to the pilot, to the level that it has filed");
    id = play_add(s, "i l j @S1 B738");
    OK(id, "fp b738 160 xxdb lumi1a lumix kugan xxdk");
    TOP(id, 10000, FTOP_SET);
    OK(id, "asfiled");
    TOP(id, 16000, FTOP_TOLD);
    OK(id, "cvia"); /* and back */
    TOP(id, 10000, FTOP_SET);
    sbx_sim_delete_all(s);
    T_CASE("a change while it climbs: up to there, but never down for it");
    id = ready(s, JET, "LUMI1A LUMIX");
    OK(id, "cto");
    PLAY_WHILE(alt(s, id) < 4000.0, 300)
        play_step(s);
    OK(0, "topalt lumi 7000");
    TOP(id, 7000, FTOP_SET);
    up_to(s, id, 400.0);
    ENDS_AT(id, 7000);
    OK(0, "topalt lumi 9000");
    up_to(s, id, 200.0);
    ENDS_AT(id, 9000);
    at = alt(s, id);
    OK(0, "topalt lumi 5000");
    up_to(s, id, 60.0);
    T_ASSERT(alt(s, id) > at - 20.0);
    ENDS_AT(id, 9000);
    OK(0, "topalt lumi 9500");
    up_to(s, id, 60.0);
    ENDS_AT(id, 9500);
    sbx_sim_delete_all(s);
    OK(0, "topalt lumi 9000");
    id = ready(s, JET, "LUMI1A LUMIX");
    OK(id, "cto");
    PLAY_WHILE(alt(s, id) < 4500.0, 300)
        play_step(s);
    OK(0, "topalt lumi 3000"); /* in the climb: it levels off soon */
    at = alt(s, id);
    up_to(s, id, 100.0);
    T_ASSERT(alt(s, id) >= at && alt(s, id) < at + 700.0);
    OK(0, "topalt lumi off");
    TOP(id, JETS, FTOP_AIRPORT);
    up_to(s, id, 100.0);
    ENDS_AT(id, JETS);
    T_CASE("another departure while it climbs");
    OK(0, "topalt lumi 5000");
    b = ready(s, JET, "LUMI1A LUMIX");
    OK(b, "cto");
    PLAY_WHILE(alt(s, b) < 1500.0, 300)
        play_step(s);
    OK(b, "sid topa2t.lumix");
    TOP(b, 14000, FTOP_PATH);
    T_ASSERT(play_at(s, b)->want_alt > 13999.0);
    sbx_sim_delete_all(s);
    T_CASE("with a heading instead of the departure it is as high");
    id = ready(s, JET, "TOPA2T.LUMIX LUMIX");
    OK(id, "cto 250");
    up_to(s, id, 500.0);
    ENDS_AT(id, 14000);
    sbx_sim_free(s);
}

static void test_command(void)
{
    sbx_sim *s = world(5), *t;
    buf saved;
    char err[200] = "";
    int i;
    T_CASE("topalt: what it says");
    SAYS(0, "topalt", play_text(TE(sweatbox_navcmd_top_none), "topalt lumi 14000"));
    SAYS(0, "topalt lumi", play_text(TE(sweatbox_navcmd_top_airport), "LUMI", JETS, PROPS));
    SAYS(0, "topalt topa", play_text(TE(sweatbox_navcmd_top_paths), "TOPA", PROPS, 14000));
    SAYS(0, "topalt velb1v", play_text(TE(sweatbox_navcmd_top_airport), "VELB", JETS, PROPS));
    SAYS(0, "topalt LUMI1A.TEVKA fl100", play_text(TE(sweatbox_navcmd_top_set), "LUMI", 10000));
    SAYS(0, "topalt lumi", play_text(TE(sweatbox_navcmd_top_set), "LUMI", 10000));
    OK(0, "topalt bano 5,000 ft");
    T_EQ_INT(play_cmd(s, 0, "topalt"), 0);
    T_EQ_INT(play_lines, 2);
    SAYS(0, "topalt lumi off", play_text(TE(sweatbox_navcmd_top_airport), "LUMI", JETS, PROPS));
    SAYS(0, "topalt", play_text(TE(sweatbox_navcmd_top_set), "BANO", 5000));
    T_CASE("topalt: refused");
    NO(0, "topalt 28l 5000", play_text(TE(sweatbox_navcmd_top_name), "28l", "topalt lumi 14000"));
    NO(0, "topalt nowhere 5000", play_text(TE(sweatbox_navcmd_top_no_sid), "XXDB", "NOWHERE"));
    NO(0, "topalt lum 5000", play_text(TE(sweatbox_navcmd_top_no_sid), "XXDB", "LUM"));
    NO(0, "topalt lumi high", TE(sweatbox_refused_altitude));
    NO(0, "topalt lumi 5000 6000", "");
    NO(0, "topalt lumi 20 ft", "");
    sbx_sim_free(s);
    s = world_at(5, 0);
    T_CASE("topalt: without navigation data any name is taken, up to 64");
    for (i = 0; i < 64; i++)
        OK(0, play_text("topalt A%c%c%c 5000", 'A' + i % 8, 'A' + i / 8, 'X'));
    NO(0, "topalt more 5000", play_text(TE(sweatbox_navcmd_top_many), 64u));
    OK(0, "topalt abax 6000");
    OK(0, "topalt aaax off");
    OK(0, "topalt more 5000");
    sbx_sim_free(s);
    T_CASE("topalt: a departure with one letter is saved and loaded too");
    s = world_at(5, 0);
    t = world_at(6, 0);
    buf_init(&saved, 8u << 20);
    OK(0, "topalt w13 5000");
    T_EQ_INT(sbx_sim_save(s, &saved), 0);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&saved), err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_EQ_INT(fms_top_set(t, sbx_sim_airport(t)->icao, "W14"), 5000);
    buf_free(&saved);
    sbx_sim_free(s);
    sbx_sim_free(t);
}

static void test_kept(void)
{
    sbx_sim *s = world(6), *t;
    uint32_t id;
    buf saved, again;
    char err[200] = "";
    sbx_air air, back;
    sbx_issues is;
    double was;
    T_CASE("top altitudes are saved, loaded and rewound");
    OK(0, "topalt lumi 9000");
    OK(0, "topalt bano 5000");
    id = ready(s, "i l j @S1 B738", "LUMI1A LUMIX");
    OK(id, "cto");
    play_run(s, 90.0);
    was = alt(s, id); /* the past is kept every ten seconds, as here */
    buf_init(&saved, 8u << 20);
    buf_init(&again, 8u << 20);
    T_EQ_INT(sbx_sim_save(s, &saved), 0);
    play_run(s, 12.0);
    OK(0, "topalt lumi 7000");
    OK(0, "topalt bano off");
    play_run(s, 48.0);
    T_ASSERT(play_at(s, id)->want_alt < 7001.0);
    OK(0, "back 60");
    TOP(id, 9000, FTOP_SET);
    T_ASSERT(fabs(alt(s, id) - was) < 1.0 && play_at(s, id)->want_alt > 8999.0);
    SAYS(0, "topalt bano", play_text(TE(sweatbox_navcmd_top_set), "BANO", 5000));
    sbx_sim_free(s);
    s = play_start(6);
    t = s;
    {
        const sbx_nav *n = nav_world();
        T_EQ_INT(sbx_sim_load(s, buf_slice(&saved), err, sizeof err), 0);
        T_EQ_STR(err, "");
        sbx_sim_set_nav(s, n, "world");
        sbx_nav_drop(n);
    }
    T_EQ_INT(sbx_sim_save(t, &again), 0);
    T_ASSERT(slice_eq(buf_slice(&saved), buf_slice(&again)));
    id = sbx_sim_at(s, 0)->id;
    TOP(id, 9000, FTOP_SET);
    sbx_sim_set_paused(s, 0);
    sbx_check_init(&play_check);
    OK(0, "topalt lumi 9500"); /* still by itself */
    up_to(s, id, 400.0);
    ENDS_AT(id, 9500);
    T_CASE("top altitudes in a scenario");
    T_EQ_INT(sbx_sim_to_scenario(s, &air), 0);
    T_EQ_INT(air.ntop, 2);
    buf_reset(&saved);
    T_EQ_INT(sbx_scenario_write(&air, &saved), 0);
    sbx_issues_init(&is);
    T_EQ_INT(sbx_scenario_read(buf_slice(&saved), &back, &is, NULL), 0);
    T_EQ_INT(is.n, 0);
    T_ASSERT(sbx_air_equal(&air, &back));
    sbx_air_free(&air);
    sbx_sim_free(s);
    s = world(7);
    OK(0, "topalt lumi 3000");
    (void)sbx_sim_add_scenario(s, &back, &is);
    SAYS(0, "topalt lumi", play_text(TE(sweatbox_navcmd_top_set), "LUMI", 9500));
    SAYS(0, "topalt bano", play_text(TE(sweatbox_navcmd_top_set), "BANO", 5000));
    sbx_sim_free(s);
    sbx_air_free(&back);
    T_CASE("top altitudes in a scenario: by hand");
    {
        static const char text[] = "{\"format\": \"openfsd scenario\", \"version\": 1, \"top_altitudes\": {\"lumi2b\": 7000, \"BANO\": 99, "
                                   "\"no name\": 5000, \"LUMI\": 8000, \"TOPA\": \"high\", \"12\": 5000}}";
        T_EQ_INT(sbx_scenario_read(slice_make(text, sizeof text - 1u), &back, &is, NULL), 0);
        T_EQ_INT(is.n, 4);
        T_EQ_INT(back.ntop, 1);
        T_EQ_STR(back.top[0].sid, "LUMI");
        T_EQ_INT(back.top[0].ft, 8000);
        sbx_air_free(&back);
    }
    sbx_issues_free(&is);
    buf_free(&saved);
    buf_free(&again);
}

void suite_sbx_top(void)
{
    test_four();
    test_told();
    test_command();
    test_kept();
}
