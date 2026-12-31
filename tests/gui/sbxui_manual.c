/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The first lesson of docs/sweatbox-manual.md, done as it is written there, with the files that it
 * gives people to download (docs/examples/sweatbox/). With a folder it leaves the manual's pictures
 * there:  SBXUI_ONLY=manual build/sbxui DIR
 * To take those of docs/images/sweatbox/ again, all of them:  make manual-pictures  */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench.h"
#include "desk.h"
#include "gui/input.h"
#include "gui/sbxctl.h"
#include "gui/sbxplace.h"
#include "gui/ui_sbxact.h"
#include "gui/ui_sbxctl.h"
#include "sbxui.h"
#include "sweatbox/native.h"
#include "text/gui.h"
#include "text/sweatbox.h"

#define FILES "docs/examples/sweatbox/"

static const char *shots;

static void shot(const char *name)
{
    char z[600];
    CHECK(bn_cut_text() == 0);
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/%s.png", shots, name);
    (void)bn_shot(z);
}

static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

static void whole_file(const char *path, buf *b)
{
    char t[4096];
    size_t n;
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    buf_init(b, SBX_FILE_MAX);
    while (f != NULL && (n = fread(t, 1, sizeof t, f)) > 0)
        buf_put(b, t, n);
    if (f != NULL)
        fclose(f);
}

static void click_at(double lat, double lon)
{
    sbx_pt p;
    double x, y;
    p.lat = lat;
    p.lon = lon;
    sbv_screen(sbc_view(tab()->c), sbc_xy(tab()->c, p), &x, &y);
    bn_click((float)x, (float)y);
}

static sbx_pt place_of(const char *cs)
{
    const v2_sbx_aircraft *a = desk_find(cs);
    sbx_pt p = {0, 0};
    CHECK(a != NULL);
    if (a != NULL) {
        p.lat = a->lat_e7 / 1e7;
        p.lon = a->lon_e7 / 1e7;
    }
    return p;
}

static void look_at(const char *cs, double nm)
{
    sbc_look(tab()->c, place_of(cs), nm);
    bn_frames(3);
}

/* The mouse is not in the picture. */
static void aside(void)
{
    bn_move(200.0f, 690.0f);
    bn_frames(3);
}

/* So many feet from it in this direction. */
static void click_beside(const char *cs, double deg, double ft)
{
    const double RAD = 3.14159265358979 / 180.0, FT_PER_DEG = 364567.0;
    sbx_pt p = place_of(cs);
    click_at(p.lat + ft * cos(deg * RAD) / FT_PER_DEG, p.lon + ft * sin(deg * RAD) / (FT_PER_DEG * cos(p.lat * RAD)));
}

/* The middle of a taxiway's longest piece. */
static void click_taxiway(const sbx_apt *a, const char *name)
{
    size_t i, k;
    double most = 0.0;
    sbx_pt at = {0, 0};
    for (i = 0; i < a->ns; i++)
        for (k = 1; a->s[i].kind == SBX_TAXIWAY && strcmp(a->s[i].name, name) == 0 && k < a->s[i].npt; k++) {
            double d = sbx_dist_ft(a->s[i].pt[k - 1u], a->s[i].pt[k]);
            if (d > most) {
                most = d;
                at.lat = (a->s[i].pt[k - 1u].lat + a->s[i].pt[k].lat) / 2.0;
                at.lon = (a->s[i].pt[k - 1u].lon + a->s[i].pt[k].lon) / 2.0;
            }
        }
    CHECK(most > 0.0);
    click_at(at.lat, at.lon);
}

static const v2_sbx_aircraft *until(const char *cs, int st, double most)
{
    const double end = bn_now + most;
    const v2_sbx_aircraft *a = desk_find(cs);
    while (bn_now < end && ((a = desk_find(cs)) == NULL || a->st != st))
        bn_frames(6);
    CHECK(a != NULL && a->st == st);
    if (a == NULL || a->st != st)
        printf("%s: wanted status %d, it is %s (%d)\n", cs, st, a ? a->status : "gone", a ? a->st : -1);
    return a;
}

/* Has the window sent this line? */
static int sent(const char *line)
{
    int i;
    for (i = 0; i < desk_sent(); i++)
        if (strcmp(desk_line(i), line) == 0)
            return 1;
    return 0;
}

/* Steps 2 and 3: the first page, and both files as somebody has them after the download. */
static void begin(const buf *airport, const buf *scenario, const sbx_air *air)
{
    char z[600];
    FILE *f;
    int i;
    for (i = 0; i < 2; i++) {
        bn_open(1360, 800, 1.0f, "");
        bn_net(SBW_ONLINE, NULL);
        desk_reset();
        desk_source.state = V2_SBX_SOURCE_READY;
        if (i == 1) { /* the next time both are there */
            desk_shelve(V2_SBX_F_AIRPORT, "EIDW", airport->p, airport->len);
            desk_shelve(V2_SBX_F_SCENARIO, "EIDW", scenario->p, scenario->len);
            desk_file[0].mine = desk_file[1].mine = 1;
            gw_copy(desk_file[0].icao, sizeof desk_file[0].icao, "EIDW");
            gw_copy(desk_file[1].icao, sizeof desk_file[1].icao, "EIDW");
            desk_file[1].aircraft = (uint32_t)air->n;
        }
        bn_frames(8);
        bn_wait(1.0);
        CHECK(tab()->s == NULL && bn_sees(T(gui_sweatbox_place_start_title)));
        if (i == 0) {
            sbw_drop(bn_w, FILES "EIDW.airport.json");
            bn_wait(1.0);
            CHECK(bn_click_on(T(gui_edit_bar_file))); /* of the editor that it opens in */
            bn_wait(0.5);
            CHECK(bn_click_on(T(gui_edit_menu_use)));
            bn_wait(2.0);
            CHECK(sent("airport EIDW") && tab()->s != NULL && strcmp(tab()->s->icao, "EIDW") == 0);
            CHECK(tab()->side == SIDE_ADD); /* "a form to add aircraft opens too" */
            CHECK(bn_click_on(T(gui_sweatbox_control_session)));
            bn_wait(0.5);
            CHECK(bn_click_on(T(gui_sweatbox_desk_nav_scenarios)));
            bn_wait(0.5);
            CHECK(bn_click_on(bn_ask(T(gui_sweatbox_desk_from_file))));
            snprintf(z, sizeof z, "%s/EIDW.scenario.json", getenv("HOME"));
            f = fopen(z, "wb");
            CHECK(f != NULL && fwrite(scenario->p, 1, scenario->len, f) == scenario->len);
            if (f != NULL)
                fclose(f);
            bn_type(z);
            bn_key(NK_KEY_ENTER);
            bn_wait(2.0);
            CHECK(sent("scenario EIDW") && tab()->desk == DESK_SHUT);
        } else {
            aside();
            shot("start");
            CHECK(bn_count(T(gui_sweatbox_desk_start)) == 2); /* beside the field, and beside the scenario */
            bn_type("eidw");
            bn_key(NK_KEY_ENTER);
            bn_wait(1.0);
            CHECK(sent("airport EIDW"));
        }
        bn_close();
    }
}

/* "More than one airport": Dublin, and four that are invented. */
static void several(const sbx_apt *a, const sbx_air *air)
{
    int i;
    bn_open(1360, 800, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(0);
    bn_frames(8);
    desk_lesson(a, air, air->title, 4.0);
    for (i = 1; i < 5; i++)
        (void)desk_add(desk_apt_no(i)->icao, desk_apt_no(i), i % 2);
    bn_wait(1.0);
    sbc_fit_airport(tab()->c);
    bn_wait(1.0);
    CHECK(spl_several(tab()->v));
    bn_chord('K', GK_MOD_CMD);
    bn_wait(0.5);
    CHECK(bn_sees(T(gui_sweatbox_place_here)) && bn_sees(T(gui_sweatbox_place_whole)));
    aside();
    shot("airports");
    bn_type(desk_apt_no(2)->icao); /* which nobody works */
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    CHECK(strcmp(tab()->ground.at, desk_apt_no(2)->icao) == 0);
    bn_close();
}

static void lesson(const sbx_apt *a, const sbx_air *air)
{
    const v2_sbx_aircraft *c;
    uint64_t id;
    bn_text t;
    char rw[SBX_NAME_MAX + 1];
    double end;
    int i;
    bn_open(1360, 800, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(0);
    bn_frames(8);
    desk_lesson(a, air, air->title, 4.0);
    bn_wait(1.0);
    /* 3. everything is there, and stands */
    CHECK(desk_find("EIN123") != NULL && desk_session[0].paused);
    end = bn_now + 10.0;
    while (!bn_sees("EIN123") && bn_now < end)
        bn_frames(1);
    CHECK(bn_click_on("EIN123"));
    sbc_fit_airport(tab()->c);
    bn_wait(0.5);
    id = desk_find("EIN123")->session;
    desk_weather(0);
    bn_wait(1.2);
    shot("control");
    ctl_active(tab(), "EIDW", rw);
    printf("the lesson: runway %s\n", rw);
    CHECK(bn_click_on(bn_fill(T(gui_sweatbox_wind_runway), rw, desk_session[0].wind)));
    bn_wait(0.6);
    CHECK(bn_click_on(T(gui_sweatbox_wind_none)));
    bn_wait(1.2);
    bn_chord(GK_ESC, 0);
    bn_wait(0.5);
    CHECK(tab()->menu == MENU_SHUT && desk_session[0].wind[0] == '\0' && desk_session[0].wind_base == V2_SBX_WIND_NONE);
    /* 4. pushed back, then to the runway */
    CHECK(bn_click_on(T(gui_sweatbox_control_go_on)));
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_push))));
    look_at("EIN123", 0.18);
    CHECK(tab()->planned == 1 && fabs(sbx_angle(tab()->plan.nose, 62.0)) < 20.0); /* the outline of it, facing away from F1 */
    {
        sbx_pt p = sbx_offset(tab()->plan.pt[tab()->plan.npt - 1u], 242.0, 150.0 / 6076.12);
        click_at(p.lat, p.lon); /* the taxiway, just left of that */
    }
    printf("the lesson: %s\n", tab()->line);
    CHECK(strncmp(tab()->line, "push ", 5) == 0 && tab()->planned == 1 && fabs(sbx_angle(tab()->plan.nose, 223.0)) < 20.0);
    aside();
    shot("push");
    bn_key(NK_KEY_ENTER);
    until("EIN123", SBX_ST_HOLD, 60.0);
    bn_wait(1.0);
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_taxi))));
    sbc_fit_airport(tab()->c);
    bn_frames(3);
    click_taxiway(a, "F1");
    click_taxiway(a, "E1");
    CHECK(bn_click_on("28L"));
    printf("the lesson: %s\n", tab()->line);
    CHECK(strstr(tab()->line, " f1 ") != NULL && strstr(tab()->line, " e1 ") != NULL && tab()->planned == 1);
    CHECK(tab()->plan.nhold == 1 && strcmp(tab()->plan.hold[0].name, "28L") == 0);
    aside();
    shot("taxi");
    bn_key(NK_KEY_ENTER);
    bn_wait(6.0);
    CHECK(sbxc_route(sbw_box(bn_w), id) != NULL);
    shot("route");
    c = until("EIN123", SBX_ST_HOLD_SHORT, 120.0);
    CHECK(c != NULL && strcmp(c->hold_short, "28L") == 0);
    /* 5. into the air */
    bn_wait(1.0);
    CHECK(bn_click_on(T(gui_sweatbox_action_line_up)));
    until("EIN123", SBX_ST_POSITION, 60.0);
    bn_wait(1.0);
    CHECK(bn_click_on(bn_fill(T(gui_sweatbox_action_take_off), "28L")));
    until("EIN123", SBX_ST_DEPARTING, 60.0);
    /* 6. one that lands, and where it is to park */
    CHECK(bn_click_on(T(gui_sweatbox_control_add)));
    CHECK(bn_click_on(T(gui_sweatbox_add_on_final)));
    CHECK(strcmp(tab()->add.runway, "28R") == 0); /* the one that BAW834 is about to land on */
    aside();
    shot("add");
    CHECK(bn_find(T(gui_sweatbox_add_add), 1, bn_count(T(gui_sweatbox_add_add)) - 1, &t));
    bn_click(t.r.x + 4.0f, t.r.y + 4.0f);
    printf("the lesson: %s\n", desk_last());
    CHECK(strstr(desk_last(), " 28r ") != NULL);
    bn_wait(1.0);
    CHECK(tab()->side == SIDE_AIRCRAFT && ctl_sel(tab()) != NULL && ctl_sel(tab())->st == SBX_ST_FINAL); /* it is selected, and the form is gone */
    c = desk_find("BAW834");
    printf("the lesson: BAW834, %s, waits %d\n", c->status, c->waits);
    /* both wait for the landing clearance: the new one gets it with the blue button, the other one in the list */
    CHECK(c->st == SBX_ST_FINAL && c->waits == V2_SBX_WAITS_YOU && ctl_sel(tab())->waits == V2_SBX_WAITS_YOU);
    CHECK(bn_count(bn_fill(T(gui_sweatbox_action_clear_to_land), "28R")) == 3);
    CHECK(bn_click_on(bn_fill(T(gui_sweatbox_action_clear_to_land), "28R")));
    printf("the lesson: %s\n", desk_last());
    CHECK(strstr(desk_last(), ": cl 28r") != NULL && strncmp(desk_last(), "BAW834", 6) != 0);
    bn_wait(1.5);
    CHECK(bn_click_on(bn_fill(T(gui_sweatbox_action_clear_to_land), "28R")));
    CHECK(strcmp(desk_last(), "BAW834: cl 28r") == 0);
    bn_wait(1.5);
    CHECK(desk_find("BAW834")->cleared_land && ctl_sel(tab())->cleared_land && bn_count(bn_fill(T(gui_sweatbox_action_clear_to_land), "28R")) == 0);
    until("BAW834", SBX_ST_CLEAR, 120.0);
    bn_chord(GK_ESC, 0);
    CHECK(bn_click_on("BAW834"));
    bn_wait(1.0);
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_taxi_to_stand))));
    bn_type("@311l");
    bn_key(NK_KEY_ENTER);
    printf("the lesson: %s\n", desk_last());
    for (i = 0; i < 6000 && desk_find("BAW834") != NULL && desk_find("BAW834")->st != SBX_ST_PARKED; i++) { /* over the runways on its way */
        const v2_sbx_aircraft *b = desk_find("BAW834");
        if (b->st == SBX_ST_HOLD_SHORT || b->st == SBX_ST_CLEAR) {
            printf("the lesson: BAW834, %s, %s\n", b->status, b->todo);
            bn_wait(0.5);
            CHECK(strcmp(b->hold_short, "16") == 0 && bn_sees(bn_fill(T(gui_sweatbox_action_cross_runway), "16"))); /* as the manual says */
            CHECK(sbx_sim_command(desk_sim(), (uint32_t)(b->session - 1000u), "res", NULL, NULL) == 0);
            bn_wait(2.0);
        }
        bn_frames(6);
    }
    bn_wait(5.0);
    c = desk_find("BAW834");
    CHECK(c != NULL && c->st == SBX_ST_PARKED); /* and there it stays */
    bn_close();
}

/* An aircraft that is in the way of another one, led round it by points. */
static void stuck(const sbx_apt *a, const sbx_air *air)
{
    bn_open(1360, 800, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(0);
    bn_frames(8);
    desk_lesson(a, air, air->title, 4.0);
    sbx_sim_set_paused(desk_sim(), 0);
    until("EIDEF", SBX_ST_HOLD_SHORT, 60.0);
    bn_wait(1.0);
    CHECK(bn_click_on("EIDEF"));
    bn_wait(1.0);
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_taxi_other))));
    look_at("EIDEF", 0.3);
    CHECK(bn_sees(T(gui_sweatbox_map_banner_point)));
    bn_hold(NK_KEY_SHIFT, 1);
    click_beside("EIDEF", 150.0, 150.0);
    click_beside("EIDEF", 190.0, 420.0);
    click_beside("EIDEF", 215.0, 800.0);
    CHECK(tab()->route.n == 3 && tab()->planned == 1);
    bn_hold(NK_KEY_SHIFT, 0);
    CHECK(bn_sees(T(gui_sweatbox_map_banner_taxi_on)));
    printf("the lesson: %s\n", tab()->line);
    aside();
    shot("points");
    bn_key(NK_KEY_ENTER);
    bn_wait(2.0);
    until("EIDEF", SBX_ST_HOLD, 60.0);
    bn_close();
}

/* "Radar vectors", from the exercises: the jet, two numbers and the blue button; and it lands. */
static void vectors(const sbx_apt *a, const sbx_air *air)
{
    const v2_sbx_aircraft *c = NULL;
    bn_text t;
    size_t i;
    bn_open(1360, 800, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(0);
    bn_frames(8);
    desk_lesson(a, air, air->title, 4.0);
    sbx_sim_set_paused(desk_sim(), 0);
    CHECK(sbx_sim_command(desk_sim(), 0, "add i l j -90 20 5000", NULL, NULL) == 0);
    bn_wait(1.5);
    for (i = 0; i < tab()->v->nac; i++)
        if (tab()->v->ac[i].alt_ft > 4500 && !tab()->v->ac[i].on_ground)
            c = &tab()->v->ac[i];
    CHECK(c != NULL);
    if (c != NULL) {
        char cs[12];
        int n;
        gw_copy(cs, sizeof cs, c->callsign);
        ctl_select(tab(), c->session, 1);
        bn_wait(1.0);
        CHECK(bn_find(T(gui_sweatbox_aircraft_heading), 1, 0, &t));
        bn_click(t.r.x + 6.0f, t.r.y + 24.0f);
        bn_type("250");
        CHECK(bn_find(T(gui_sweatbox_aircraft_altitude), 1, 0, &t));
        bn_click(t.r.x + 6.0f, t.r.y + 24.0f);
        bn_type("3000");
        bn_key(NK_KEY_ENTER);
        bn_wait(1.0);
        c = desk_find(cs);
        CHECK(c != NULL && (int)c->want_hdg == 250 && (int)c->want_alt == 3000);
        bn_wait(20.0);
        n = desk_sent();
        CHECK(bn_click_on(bn_fill(T(gui_sweatbox_action_cleared_runway), "28R"))); /* what the manual says; not the runway that the Cessna taxies to */
        bn_wait(1.0);
        CHECK(desk_sent() == n + 1 && strcmp(strchr(desk_last(), ' ') + 1, "app 28r") == 0);
        (void)until(cs, SBX_ST_LANDING, 900.0);
    }
    bn_close();
}

/* The two editors, with the files as they are. */
static void editors(void)
{
    bn_open(1360, 800, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(0);
    bn_frames(8);
    sbw_drop(bn_w, FILES "EIDW.airport.json");
    bn_wait(1.0);
    CHECK(bn_click_on("S"));
    aside();
    shot("airport");
    sbw_drop(bn_w, FILES "EIDW.scenario.json");
    bn_wait(1.0);
    CHECK(bn_click_on("EIN123"));
    aside();
    shot("scenario");
    bn_close();
}

void manual_lesson(const char *to)
{
    buf one, two;
    sbx_apt a;
    sbx_air air;
    shots = to;
    whole_file(FILES "EIDW.airport.json", &one);
    whole_file(FILES "EIDW.scenario.json", &two);
    CHECK(sbx_airport_read(slice_make(one.p, one.len), &a, NULL, NULL) == 0);
    CHECK(sbx_scenario_read(slice_make(two.p, two.len), &air, NULL, NULL) == 0);
    begin(&one, &two, &air);
    lesson(&a, &air);
    several(&a, &air);
    stuck(&a, &air);
    vectors(&a, &air);
    editors();
    sbx_apt_free(&a);
    sbx_air_free(&air);
    buf_free(&one);
    buf_free(&two);
}
