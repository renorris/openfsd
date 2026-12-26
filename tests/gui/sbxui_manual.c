/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The first lesson of docs/sweatbox-manual.md, done as it is written there, with the files that it
 * gives people to download (docs/examples/sweatbox/). With a folder it leaves the manual's pictures
 * there:  SBXUI_ONLY=manual build/sbxui DIR  */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench.h"
#include "desk.h"
#include "gui/input.h"
#include "gui/sbxctl.h"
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

static void lesson(const sbx_apt *a, const sbx_air *air)
{
    const v2_sbx_aircraft *c;
    uint64_t id;
    bn_text t;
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
    shot("control");
    /* 4. pushed back, then to the runway */
    CHECK(bn_click_on(T(gui_sweatbox_control_go_on)));
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_push))));
    look_at("EIN123", 0.18);
    click_beside("EIN123", 266.0, 640.0); /* the taxiway, on the side of F1 */
    printf("the lesson: %s\n", tab()->line);
    CHECK(strncmp(tab()->line, "push ", 5) == 0 && tab()->planned == 1);
    aside();
    shot("push");
    bn_key(NK_KEY_ENTER);
    until("EIN123", SBX_ST_HOLD, 60.0);
    bn_wait(1.0);
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_taxi_other))));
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
    CHECK(bn_click_on(T(gui_sweatbox_action_take_off)));
    until("EIN123", SBX_ST_DEPARTING, 60.0);
    /* 6. one that lands, and where it is to park */
    CHECK(bn_click_on(T(gui_sweatbox_control_add)));
    CHECK(bn_click_on(T(gui_sweatbox_add_on_final)));
    CHECK(bn_click_on("28R"));
    aside();
    shot("add");
    CHECK(bn_find(T(gui_sweatbox_add_add), 1, bn_count(T(gui_sweatbox_add_add)) - 1, &t));
    bn_click(t.r.x + 4.0f, t.r.y + 4.0f);
    printf("the lesson: %s\n", desk_last());
    CHECK(strstr(desk_last(), " 28r ") != NULL);
    bn_wait(1.0);
    until("BAW834", SBX_ST_CLEAR, 120.0);
    bn_chord(GK_ESC, 0);
    CHECK(bn_click_on("BAW834"));
    bn_wait(1.0);
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_taxi))));
    bn_type("@311l");
    bn_key(NK_KEY_ENTER);
    printf("the lesson: %s\n", desk_last());
    for (i = 0; i < 6000 && desk_find("BAW834") != NULL; i++) { /* over the runways on its way */
        const v2_sbx_aircraft *b = desk_find("BAW834");
        if (b->st == SBX_ST_HOLD_SHORT || b->st == SBX_ST_CLEAR) {
            printf("the lesson: BAW834, %s, %s\n", b->status, b->todo);
            CHECK(sbx_sim_command(desk_sim(), (uint32_t)(b->session - 1000u), "res", NULL, NULL) == 0);
            bn_wait(2.0);
        }
        bn_frames(6);
    }
    CHECK(desk_find("BAW834") == NULL);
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
    CHECK(bn_click_on(T(gui_sweatbox_map_click_points)));
    click_beside("EIDEF", 150.0, 150.0);
    click_beside("EIDEF", 190.0, 420.0);
    click_beside("EIDEF", 215.0, 800.0);
    CHECK(tab()->route.nclick == 3 && tab()->planned == 1);
    CHECK(bn_sees(T(gui_sweatbox_control_way_keys_points)));
    printf("the lesson: %s\n", tab()->line);
    aside();
    shot("points");
    bn_key(NK_KEY_ENTER);
    bn_wait(2.0);
    until("EIDEF", SBX_ST_HOLD, 60.0);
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
    lesson(&a, &air);
    stuck(&a, &air);
    editors();
    sbx_apt_free(&a);
    sbx_air_free(&air);
    buf_free(&one);
    buf_free(&two);
}
