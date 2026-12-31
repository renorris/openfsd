/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* make sbx-check: what the window shows while it waits for the server. What was pressed says so at once and cannot be pressed again, the
 * rest says what is loaded, it moves, and nothing flashes when the server is quick. */
#include <stdio.h>
#include <string.h>

#include "bench.h"
#include "desk.h"
#include "gui/input.h"
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"
#include "sbxui.h"
#include "sweatbox/native.h"
#include "text/gui.h"
#include "../unit/nav_world.h"

static const char *shots, *size_name = "";
static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

static void shot(const char *name)
{
    char z[900];
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/busy-%s%s.png", shots, name, size_name);
    CHECK(bn_shot(z) == 0);
}

/* Something goes round: the next frame is another one, and the window asks for it. */
static int moves(void)
{
    const uint64_t was = bn_hash();
    const double next = sbw_next(bn_w, bn_now);
    bn_wait(0.1);
    return next >= bn_now - 0.1 - 1e-6 && next < bn_now && bn_hash() != was;
}

static int rests(void)
{
    const uint64_t was = bn_hash();
    bn_wait(0.1);
    return bn_hash() == was;
}

/* The map asks for a stand to click, in many words or in few. */
static int stand_wanted(void) { return bn_sees(T(gui_sweatbox_map_banner_stand)) || bn_sees(T(gui_sweatbox_map_banner_stand_short)); }

static float y_of(const char *z)
{
    bn_text t;
    return bn_find(z, 1, 0, &t) ? t.r.y : -1.0f;
}

static void shelve_airport(const char *name)
{
    buf b;
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_airport_write(desk_apt(1), &b) == 0);
    desk_shelve(V2_SBX_F_AIRPORT, name, (const char *)b.p, b.len);
    buf_free(&b);
}

/* The first page, with the airports of the world and what desk_scene has on the shelf. */
static void nothing_yet(int w, int h, const char *last, int running)
{
    bn_open(w, h, 1.0f, "");
    sbw_conf_set(bn_w, CTL_CONF_AIRPORT, last);
    desk_reset();
    desk_scene(0);
    if (!running)
        desk_sessions = 0;
    desk_current = 0;
    desk_source.state = V2_SBX_SOURCE_READY;
    bn_net(SBW_ONLINE, NULL);
    bn_wait(0.8);
    CHECK(bn_says(T(gui_sweatbox_place_start_title)) && rests());
}

/* An airport to begin with: Start, the layout, and the map. */
static void an_airport(int w, int h)
{
    char loading[80], part[80];
    int sent, starts;
    float y;
    nothing_yet(w, h, "ZZMA", 0);
    gw_copy(loading, sizeof loading, bn_fill(T(gui_sweatbox_wait_airport), "ZZMA"));
    starts = bn_count(T(gui_sweatbox_desk_start));
    y = y_of(T(gui_sweatbox_desk_nav_scenarios));
    CHECK(starts >= 2 && y > 0.0f && !bn_sees(loading));
    desk_hold = 1;
    sent = desk_sent();
    bn_key(NK_KEY_ENTER);
    bn_frames(2);
    CHECK(desk_sent() == sent + 1 && strcmp(desk_last(), "airport ZZMA") == 0);
    CHECK(bn_says(loading) && moves());
    CHECK(bn_count(T(gui_sweatbox_desk_start)) == starts - 1); /* something goes round in its place */
    CHECK(y_of(T(gui_sweatbox_desk_nav_scenarios)) == y);
    bn_wait(0.6);
    bn_key(NK_KEY_ENTER); /* once is enough, */
    bn_frames(2);
    CHECK(bn_click_on(T(gui_sweatbox_desk_start))); /* and nothing else begins, which says why */
    bn_wait(0.2);
    CHECK(desk_sent() == sent + 1 && bn_says(T(gui_sweatbox_off_loading)));
    CHECK(!bn_says(T(gui_sweatbox_wait_long)));
    shot("start");
    bn_wait(4.0);
    CHECK(bn_sees(T(gui_sweatbox_wait_long)) && y_of(T(gui_sweatbox_desk_nav_scenarios)) == y);
    shot("start-long");
    desk_late = 45;
    desk_hold = 0;
    bn_wait(1.0);
    snprintf(part, sizeof part, "%s", bn_fill(T(gui_sweatbox_wait_airport_part), "ZZMA", 44));
    CHECK(tab()->s != NULL && tab()->apt == NULL);
    CHECK(bn_sees(part) && moves());
    CHECK(!bn_sees(T(gui_sweatbox_map_banner_no_airport)) && !bn_says(T(gui_sweatbox_place_start_title)));
    shot("layout");
    desk_late = 0;
    desk_tell();
    bn_wait(1.0);
    CHECK(tab()->apt != NULL && strcmp(tab()->icao, "ZZMA") == 0 && !bn_sees(loading) && !bn_sees(part));
    CHECK(tab()->side == SIDE_ADD && stand_wanted());
    CHECK(!bn_says(T(gui_sweatbox_off_loading))); /* that is over, too */
    shot("there");

    desk_hold = 2; /* another one, with the form open: there is no stand to click yet */
    ctl_say(tab(), 0, "airport EIZB");
    bn_wait(0.5);
    CHECK(bn_says(bn_fill(T(gui_sweatbox_wait_airport), "EIZB")) && !stand_wanted() && moves());
    shot("another");
    bn_wait(45.0); /* it may take a minute, and the map goes there all the same */
    CHECK(bn_says(T(gui_sweatbox_wait_long)));
    shot("another-long");
    desk_hold = 0;
    bn_wait(1.5);
    CHECK(strcmp(tab()->ground.at, "EIZB") == 0 && tab()->apt != NULL && stand_wanted());
    bn_close();
}

/* It is refused, or nobody answers: the page is as it was, and says why. */
static void it_does_not_come(void)
{
    int sent;
    nothing_yet(1360, 800, "ZZMA", 0);
    desk_hold = 1;
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    desk_refuse("airport", "There is no layout of it.");
    desk_hold = 0;
    bn_wait(0.2);
    CHECK(bn_sees("There is no layout of it.") && !bn_sees(bn_fill(T(gui_sweatbox_wait_airport), "ZZMA")) && rests());
    CHECK(bn_says(T(gui_sweatbox_place_start_text)));
    shot("refused");
    desk_silent = 1;
    sent = desk_sent();
    bn_key(NK_KEY_ENTER); /* it can be tried again */
    bn_wait(1.0);
    CHECK(desk_sent() == sent + 1 && bn_says(bn_fill(T(gui_sweatbox_wait_airport), "ZZMA")));
    bn_wait(15.0);
    CHECK(!bn_sees(bn_fill(T(gui_sweatbox_wait_airport), "ZZMA")) && !bn_sees(T(gui_sweatbox_wait_long)) && tab()->toast_on);
    desk_silent = 0;
    bn_close();
}

/* What else a session begins with: the row or the tile says it, and stays until the session is here. */
static void other_beginnings(void)
{
    const char *name;
    int i;
    nothing_yet(1360, 800, "ZZMA", 0);
    desk_hold = 1;
    CHECK(bn_click_on(T(gui_sweatbox_desk_start))); /* the last scenario */
    bn_wait(0.5);
    CHECK(strncmp(desk_last(), "scenario ", 9) == 0);
    name = desk_last() + 9;
    CHECK(bn_says(bn_fill(T(gui_sweatbox_wait_scenario), name)) && bn_count(T(gui_sweatbox_wait_row)) == 1 && moves());
    shot("scenario");
    desk_hold = 0;
    bn_wait(1.0);
    CHECK(tab()->s != NULL && tab()->desk == DESK_SHUT && !bn_sees(T(gui_sweatbox_wait_row)));
    bn_close();

    nothing_yet(1360, 800, "ZZMA", 0);
    desk_hold = 1;
    ctl_desk_go(tab(), DESK_SCENARIOS); /* "Show all" */
    bn_wait(0.5);
    CHECK(bn_click_on(T(gui_sweatbox_desk_start)));
    bn_wait(0.5);
    CHECK(tab()->desk == DESK_SCENARIOS && bn_count(T(gui_sweatbox_wait_row)) == 1 && moves());
    shot("scenarios");
    desk_hold = 0;
    for (i = 0; i < 60; i++) { /* and no other page comes in between */
        bn_frames(1);
        CHECK(!bn_says(T(gui_sweatbox_place_start_title)));
    }
    CHECK(tab()->s != NULL && tab()->desk == DESK_SHUT);
    bn_close();

    nothing_yet(1360, 800, "ZZMA", 1);
    desk_hold = 1;
    CHECK(bn_click_on(T(gui_sweatbox_desk_sessions_join)));
    bn_wait(0.5);
    CHECK(bn_count(T(gui_sweatbox_wait_join)) == 2 && moves()); /* under the field, and in its tile */
    shot("join");
    desk_hold = 0;
    bn_wait(1.0);
    CHECK(tab()->s != NULL && !bn_sees(T(gui_sweatbox_wait_join)));
    bn_close();

    nothing_yet(1360, 800, "", 0);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_key(NK_KEY_DEL);
    bn_wait(0.3);
    desk_hold = 1;
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(strcmp(desk_last(), "open") == 0 && bn_says(T(gui_sweatbox_wait_open)) && moves());
    desk_hold = 0;
    bn_wait(0.5);
    CHECK(tab()->s != NULL && !bn_sees(T(gui_sweatbox_wait_open)));
    bn_close();
}

/* In a session: a scenario, the clock that runs ahead, the navigation data. A quick server is not noticed. */
static void in_a_session(void)
{
    const sbx_nav *n;
    buf b;
    int i;
    bn_open(1360, 800, 1.0f, "");
    desk_reset();
    desk_scene(3);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(0.8);
    desk_hold = 1;
    ctl_desk_go(tab(), DESK_SCENARIOS);
    bn_wait(0.5);
    CHECK(bn_click_on(T(gui_sweatbox_desk_use)));
    bn_wait(0.5);
    CHECK(tab()->desk == DESK_SHUT && strncmp(desk_last(), "scenario ", 9) == 0);
    CHECK(bn_says(bn_fill(T(gui_sweatbox_wait_scenario), desk_last() + 9)) && moves());
    shot("use");
    desk_hold = 0;
    bn_wait(0.5);
    CHECK(tab()->wait.what == WAIT_NOTHING && !bn_sees(bn_fill(T(gui_sweatbox_wait_scenario), desk_last() + 9)));
    ctl_say(tab(), 0, "join 1");
    for (i = 0; i < 30; i++) {
        bn_frames(1);
        CHECK(!bn_sees(T(gui_sweatbox_wait_join)));
    }
    desk_hold = 1;
    ctl_say(tab(), 0, "skip 300");
    bn_wait(0.5);
    CHECK(bn_says(T(gui_sweatbox_wait_skip)) && moves());
    desk_hold = 0;
    bn_wait(0.5);
    CHECK(!bn_sees(T(gui_sweatbox_wait_skip)));

    n = nav_world();
    buf_init(&b, SBX_NAV_FILE_MAX);
    CHECK(n != NULL && sbx_nav_write(n, &b) == 0);
    desk_shelve(V2_SBX_F_NAVDATA, "XXDB 2601", (const char *)b.p, b.len);
    desk_late = 30;
    CHECK(desk_navdata("XXDB 2601", 0) == 0);
    buf_free(&b);
    sbx_nav_drop(n);
    bn_wait(0.5);
    CHECK(sbxc_nav(sbw_box(bn_w)) == SBXC_NAVDATA_COMING && tab()->nav->coming[0] != '\0');
    CHECK(bn_click_on(T(gui_sweatbox_navigation_layers)));
    bn_wait(0.3);
    CHECK(bn_says(tab()->nav->coming) && !bn_says(T(gui_sweatbox_navdata_private_other)));
    shot("navdata");
    ctl_desk_go(tab(), DESK_NAVDATA);
    bn_wait(0.3);
    CHECK(bn_says(tab()->nav->coming));
    shot("navdata-page");
    desk_late = 0;
    desk_tell();
    bn_wait(0.5);
    CHECK(sbxc_nav(sbw_box(bn_w)) == SBXC_NAVDATA_HERE && tab()->nav->coming[0] == '\0' && tab()->nav->set != NULL);
    bn_close();
}

/* A file for an editor: its row says so, and over the editor there is a card. */
static void for_an_editor(void)
{
    static const char scenario[] = "{\"format\":\"openfsd scenario\",\"version\":1,\"title\":\"Late\",\"airport\":\"EIZZ\",\"aircraft\":[]}\n";
    bn_text t;
    bn_open(1360, 800, 1.0f, "");
    desk_reset();
    desk_scene(1);
    desk_files = 0;
    desk_shelve(V2_SBX_F_SCENARIO, "late", scenario, sizeof scenario - 1u);
    shelve_airport("EIZZ");
    bn_net(SBW_ONLINE, NULL);
    bn_wait(0.8);
    ctl_desk_go(tab(), DESK_SCENARIOS);
    bn_wait(0.5);
    CHECK(bn_find("late", 1, 0, &t));
    bn_move(t.r.x + 4.0f, t.r.y + 4.0f);
    bn_wait(0.5);
    desk_hold = 1;
    CHECK(bn_click_on(T(gui_sweatbox_desk_edit)));
    bn_wait(0.4);
    bn_move(20.0f, 700.0f); /* the row says it also without the mouse there */
    bn_wait(0.2);
    CHECK(bn_says(T(gui_sweatbox_wait_edit)) && moves() && sbw_tab_shown(bn_w) == SBW_CONTROL);
    shot("edit");
    desk_hold = 0;
    bn_wait(0.5);
    CHECK(sbw_tab_shown(bn_w) == SBW_SCENARIO);

    bn_control();
    bn_wait(0.5);
    desk_late = 60;
    sbw_editor(bn_w, SBW_AIRPORT); /* the airport that the map is at */
    bn_wait(0.6);
    CHECK(sbw_tab_shown(bn_w) == SBW_AIRPORT && bn_sees(bn_fill(T(gui_sweatbox_wait_file_part), "EIZZ", 59)) && moves());
    shot("editor");
    desk_late = 0;
    bn_wait(0.8);
    CHECK(!bn_sees(bn_fill(T(gui_sweatbox_wait_file), "EIZZ")) && rests());
    shot("editor-there");
    bn_close();
}

/* Before the server has said anything, and when the connection is lost. */
static void the_connection(void)
{
    bn_open(1000, 700, 1.0f, "");
    bn_net(SBW_CONNECTING, NULL);
    bn_wait(0.3);
    CHECK(bn_says(T(gui_sweatbox_nothing_connecting)) && moves());
    shot("connecting");
    bn_net(SBW_FAILED, "");
    bn_wait(0.3);
    CHECK(bn_says(T(gui_sweatbox_nothing_failed)) && rests());
    bn_net(SBW_LOST, "");
    bn_wait(0.3);
    CHECK(bn_says(T(gui_sweatbox_nothing_lost)) && moves());
    bn_close();
}

/* The server looks for what is typed. */
static void a_search(void)
{
    nothing_yet(1360, 800, "ZZMA", 0);
    desk_hold = 1;
    bn_type("mer");
    bn_wait(0.1);
    CHECK(tab()->wait.spins == 0);
    bn_wait(0.5);
    CHECK(tab()->wait.spins && moves());
    shot("search");
    desk_hold = 0;
    bn_wait(0.5);
    CHECK(tab()->wait.spins == 0 && bn_sees("ZZMA"));
    bn_close();
}

void it_takes_a_while(const char *dir)
{
    shots = dir;
    an_airport(1360, 800);
    size_name = "-small";
    an_airport(820, 560);
    size_name = "";
    it_does_not_come();
    other_beginnings();
    in_a_session();
    for_an_editor();
    the_connection();
    a_search();
}
