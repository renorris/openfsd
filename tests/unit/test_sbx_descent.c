/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The top of descent (fms_top_of_descent in sweatbox/fmsvert.c), at the invented airport of nav_world.h: it is where the aircraft
 * really leaves its cruising altitude when it is told `dvia` or goes down by itself, and one that nobody tells asks for it. */
#include <math.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/fms.h"

static sbx_sim *world(uint64_t seed)
{
    const sbx_nav *n = nav_world();
    sbx_apt a;
    sbx_sim *s;
    T_EQ_INT(nav_world_apt(&a), 0);
    s = play_start_on(&a, seed);
    sbx_apt_free(&a);
    T_ASSERT(n != NULL);
    sbx_sim_set_nav(s, n, "world");
    sbx_nav_drop(n);
    return s;
}

/* Over KUGAN, 80 miles from where its arrival begins. */
static uint32_t cruises(sbx_sim *s, const char *what)
{
    uint32_t id = play_add(s, play_text("i l j KUGAN %s", what));
    OK(id, "star lumi2r.lumix 28l");
    OK(id, "dct lumix");
    play_run(s, 30.0);
    return id;
}

#define TOD(id, how) T_EQ_INT(play_at(s, (id))->tod, (how))
#define STATUS(id, want) T_ASSERT(play_like(play_at(s, (id))->status, (want)))

/* Flies until it leaves its altitude: the miles over the ground to where that was said to be. */
static double begins_off(sbx_sim *s, uint32_t id, double secs)
{
    double alt = play_at(s, id)->alt_ft, said = play_at(s, id)->tod_nm, flown = 0.0;
    PLAY_WHILE(play_at(s, id)->alt_ft > alt - 60.0, secs) {
        play_step(s);
        flown += play_at(s, id)->gs_kt * 0.2 / 3600.0;
    }
    return flown - said;
}

static void test_told(void)
{
    sbx_sim *s = world(21);
    uint32_t id = cruises(s, "36000 B738"), since;
    double nm = play_at(s, id)->tod_nm;
    T_CASE("top of descent: known from far away, and nobody has to do anything yet");
    TOD(id, SBX_TOD_TOLD);
    T_ASSERT(nm > 20.0 && nm < 40.0);
    T_EQ_INT(play_at(s, id)->tod_due, 0);
    T_EQ_INT(play_at(s, id)->waits, SBX_WAITS_NO);
    OK(id, "where");
    T_ASSERT(play_lines >= 2u);

    T_CASE("top of descent: two minutes before it, its pilot asks, once");
    play_heard[0] = '\0';
    PLAY_WHILE(play_at(s, id)->waits != SBX_WAITS_YOU, 400.0)
        play_step(s);
    nm = play_at(s, id)->tod_nm / play_at(s, id)->gs_kt * 3600.0;
    T_ASSERT(nm > 115.0 && nm <= 120.5);
    since = play_at(s, id)->waits_s;
    T_ASSERT(strstr(play_heard, TE(sweatbox_fmsreport_top_of_descent)) != NULL);
    STATUS(id, play_text(TE(sweatbox_status_top_of_descent), (int)floor(play_at(s, id)->tod_nm + 0.5)));
    play_heard[0] = '\0';
    play_run(s, 200.0);

    T_CASE("top of descent: past it, it still waits");
    TOD(id, SBX_TOD_TOLD);
    T_ASSERT(play_at(s, id)->tod_nm < -5.0);
    T_EQ_INT(play_at(s, id)->waits, SBX_WAITS_YOU);
    T_EQ_INT(play_at(s, id)->waits_s, since);
    STATUS(id, TE(sweatbox_status_past_top_of_descent));
    T_EQ_STR(play_heard, "");
    T_ASSERT(fabs(play_at(s, id)->alt_ft - 36000.0) < 50.0);

    T_CASE("top of descent: told to go down, it waits no more, and where it levels off it has another one");
    OK(id, "dm 26000");
    T_EQ_INT(play_at(s, id)->waits, SBX_WAITS_NO);
    play_run(s, 60.0);
    TOD(id, SBX_TOD_NONE);
    PLAY_WHILE(play_at(s, id)->tod == SBX_TOD_NONE, 600.0)
        play_step(s);
    TOD(id, SBX_TOD_TOLD);
    T_ASSERT(fabs(play_at(s, id)->alt_ft - 26000.0) < 260.0);

    T_CASE("top of descent: none on a heading");
    OK(id, "fh 090");
    TOD(id, SBX_TOD_NONE);
    T_EQ_INT(play_at(s, id)->waits, SBX_WAITS_NO);
    sbx_sim_free(s);
}

static void test_flown(void)
{
    static const char *const WHAT[] = {"36000 B738", "28000 A320", "39000 B744", "24000 DH8D"};
    static const char *const WIND[] = {"wind none", "wind fl300 270/90", "wind fl300 090/90"};
    size_t i, k;
    T_CASE("top of descent: with `dvia` it goes down where that was said, also in the wind");
    for (i = 0; i < sizeof WHAT / sizeof *WHAT; i++)
        for (k = 0; k < sizeof WIND / sizeof *WIND; k++) {
            sbx_sim *s = world(22);
            uint32_t id;
            double before, by;
            OK(0, WIND[k]);
            id = cruises(s, WHAT[i]);
            before = play_at(s, id)->tod_nm;
            TOD(id, SBX_TOD_TOLD);
            OK(id, "dvia");
            TOD(id, SBX_TOD_ITSELF);
            T_EQ_INT(play_at(s, id)->tod_due, 0);
            T_ASSERT(fabs(play_at(s, id)->tod_nm - before) < 3.0);
            by = begins_off(s, id, 2400.0);
            t_checks++;
            if (fabs(by) > 2.0)
                t_fail(__FILE__, __LINE__, "%s, %s: %.1f NM from where it was said to be", WHAT[i], WIND[k], by);
            T_EQ_INT(play_at(s, id)->waits, SBX_WAITS_NO);
            TOD(id, SBX_TOD_NONE);
            sbx_sim_free(s);
        }
}

static void test_none(void)
{
    sbx_sim *s = world(23);
    uint32_t id;
    T_CASE("top of descent: who goes down by itself never asks");
    id = cruises(s, "36000 B738");
    OK(id, "fp b738 360 eidw lumix lumi2r xxdb");
    OK(id, "asfiled");
    OK(id, "dct lumix");
    play_run(s, 5.0);
    TOD(id, SBX_TOD_ITSELF);
    T_ASSERT(fabs(begins_off(s, id, 2400.0)) < 2.0);
    T_EQ_INT(play_at(s, id)->waits, SBX_WAITS_NO);

    T_CASE("top of descent: `pd` leaves it to the pilot");
    id = cruises(s, "36000 B738");
    OK(id, "expect ils 28l");
    OK(id, "pd 8000");
    TOD(id, SBX_TOD_ITSELF);

    T_CASE("top of descent: not below, and not for who flies by sight");
    id = cruises(s, "9000 B738");
    TOD(id, SBX_TOD_NONE);
    id = play_add(s, "v s p KUGAN 5500 C172");
    OK(id, "dct lumix");
    play_run(s, 10.0);
    TOD(id, SBX_TOD_NONE);

    T_CASE("top of descent: not while it holds, and again after that");
    id = cruises(s, "36000 B738");
    OK(id, "hhere");
    PLAY_WHILE(play_at(s, id)->lnav != LNAV_HOLD, 600.0)
        play_step(s);
    TOD(id, SBX_TOD_NONE);
    OK(id, "dct lumix");
    play_run(s, 5.0);
    TOD(id, SBX_TOD_TOLD);
    sbx_sim_free(s);
}

void suite_sbx_descent(void)
{
    test_told();
    test_flown();
    test_none();
}
