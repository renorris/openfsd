/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A session that spans several airports, as an instructor uses it: the first page, the list under the airport button, where the map
 * goes and what the server hears of that, new aircraft at any of them, who waits, and X-Plane's layouts for a session that needs
 * them. What each task takes in clicks and keys is counted (SBXUI_COUNT=1 prints it). With a directory: pictures of one airport and
 * of five, at three sizes. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bench.h"
#include "desk.h"
#include "gui/input.h"
#include "gui/sbxeds.h"
#include "gui/sbxctl.h"
#include "gui/ui_sbxctl.h"
#include "sbxui.h"
#include "text/gui.h"
#include "text/sweatbox.h"

static const char *shots;

static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

static void shot(const char *name)
{
    char z[900];
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/world-%s.png", shots, name);
    CHECK(bn_shot(z) == 0);
}

static void scene(int w, int h, int places, int n)
{
    int i;
    bn_open(w, h, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene_at(places, n);
    for (i = 0; i < desk_nmore; i++)
        gw_copy(desk_more[i].r.wind, sizeof desk_more[i].r.wind, "040/9");
    bn_frames(8);
    bn_wait(0.8);
}

static int near(float a, float b) { return fabsf(a - b) <= 1.0f; }

/* The bar stands over what is under it: the margins are the same everywhere, two halves over the list, three thirds over the panel. */
static void even_bar(int looks_only)
{
    const struct nk_rect all = bn_window();
    const float side = all.w < 1100.0f ? 270.0f : 300.0f, list = all.w < 1100.0f ? 240.0f : 300.0f, edge = GW_EDGE, gap = 8.0f, third = (side - 2.0f * edge - 2.0f * gap) / 3.0f;
    struct nk_rect b[12];
    const int n = bn_boxes(nk_rect(0, 0, all.w, 40.0f), b, 12);
    int i;
    CHECK(near(sbc_view(tab()->c)->x, list)); /* the bar's lines go on below it */
    CHECK(n == 7 + looks_only);
    if (n != 7 + looks_only)
        return;
    for (i = 0; i < n; i++)
        CHECK(near(b[i].y, 6.0f) && near(b[i].h, 28.0f));
    CHECK(near(b[0].x, edge) && near(b[0].w, (list - 2.0f * edge - gap) / 2.0f)); /* Pause */
    CHECK(near(b[1].x, list + edge));                                              /* the airport */
    CHECK(near(b[2].x, b[1].x + b[1].w + gap));                                    /* the wind */
    CHECK(!looks_only || near(b[3].x, b[2].x + b[2].w + gap));
    CHECK(b[2 + looks_only].x + b[2 + looks_only].w < all.w - side - edge);
    i = 3 + looks_only;
    CHECK(near(b[i].x, all.w - side + edge) && near(b[i + 1].x + b[i + 1].w - b[i].x, third));     /* back, with its menu */
    CHECK(near(b[i + 2].x, b[i].x + third + gap) && near(b[i + 2].w, third));
    CHECK(near(b[i + 3].x + b[i + 3].w, all.w - edge) && near(b[i + 3].w, third));
    CHECK(control_in_line());
}

/* The wind in the bar is that at the airport on the button beside it. */
static int wind_here(void)
{
    const char *z = ctl_wind_at(tab(), tab()->ground.at);
    return z[0] != '\0' && strcmp(z, strcmp(tab()->ground.at, "EIZZ") == 0 ? tab()->s->wind : "040/9") == 0 && bn_sees(z);
}

/* At an airport that nobody works, in each size. */
static void bar_elsewhere(void)
{
    static const int size[][2] = {{900, 560}, {1100, 700}, {1360, 800}, {2560, 1440}};
    char z[40];
    size_t i;
    for (i = 0; i < sizeof size / sizeof size[0]; i++) {
        scene(size[i][0], size[i][1], 1, 16);
        gw_copy(desk_add("EIZB", desk_apt_no(2), 0)->wind, sizeof desk_more[0].r.wind, "040/9");
        bn_wait(1.0);
        CHECK(wind_here());
        bn_chord('K', GK_MOD_CMD);
        bn_type("eizb");
        bn_hold(NK_KEY_SHIFT, 1);
        bn_key(NK_KEY_ENTER);
        bn_hold(NK_KEY_SHIFT, 0);
        bn_wait(1.0);
        CHECK(strcmp(tab()->ground.at, "EIZB") == 0 && bn_sees(T(gui_sweatbox_place_work_here)) && wind_here());
        even_bar(1);
        snprintf(z, sizeof z, "looks-%d", size[i][0]);
        shot(z);
        CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
        bn_close();
    }
}

/* The command field goes from margin to margin. */
static void even_foot(void)
{
    const struct nk_rect all = bn_window();
    struct nk_rect b[12];
    const int n = bn_boxes(nk_rect(0, all.h - 40.0f, all.w, 40.0f), b, 12);
    CHECK(n == 2 && near(b[1].x + b[1].w, all.w - GW_EDGE) && near(b[0].x + b[0].w + 6.0f, b[1].x));
    if (n == 2) /* who it is for stands at its left, as wide as Send */
        CHECK(near(b[0].x, tab()->sel != 0 ? GW_EDGE + b[1].w + 6.0f : GW_EDGE));
}

static void pictures(void)
{
    static const int size[][2] = {{900, 560}, {1360, 800}, {2560, 1440}};
    char z[80];
    size_t i;
    int k;
    for (i = 0; i < 3; i++)
        for (k = 1; k <= 5; k += 4) {
#define PICTURE(what) (snprintf(z, sizeof z, "%d-%d-%s", size[i][0], k, what), shot(z), CHECK(bn_cut_text() == 0), CHECK(bn_crossed() == 0))
            scene(size[i][0], size[i][1], k, k == 1 ? 16 : 30);
            PICTURE("plain");
            even_bar(0);
            text_snprintf(z, sizeof z, TN(gui_sweatbox_control_to_come, 2), 2, "0:45");
            CHECK(bn_sees(z) && wind_here()); /* in the small window, too */
            even_foot();
            ctl_select(tab(), desk_find("EIN12A")->session, 1);
            bn_wait(0.6);
            PICTURE("selected");
            even_bar(0);
            even_foot();
            ctl_select(tab(), desk_find("RYR4CX")->session, 1);
            bn_wait(1.0);
            PICTURE("elsewhere");
            text_snprintf(z, sizeof z, TN(gui_sweatbox_control_to_come, 2), 2, "0:45");
            CHECK(bn_sees(z) && wind_here());
            even_bar(0);
            bn_chord(GK_ESC, 0);
            bn_chord('K', GK_MOD_CMD);
            bn_wait(0.3);
            PICTURE("list");
            bn_chord(GK_ESC, 0);
            bn_chord('N', GK_MOD_CMD);
            bn_wait(0.3);
            PICTURE("add");
            even_bar(0);
            bn_chord(GK_ESC, 0);
            bn_click_on(T(gui_sweatbox_control_session));
            bn_wait(0.3);
            PICTURE("menu");
            bn_chord(GK_ESC, 0);
            bn_click_on(T(gui_sweatbox_map_fit_all));
            bn_wait(0.8);
            PICTURE("whole");
            bn_chord('D', GK_MOD_CMD);
            bn_wait(0.3);
            PICTURE("sessions");
            CHECK(control_in_line());
            bn_chord('3', GK_MOD_CMD);
            bn_wait(0.5);
            PICTURE("editor");
            bn_close();
            if (k == 1) {
                bn_open(size[i][0], size[i][1], 1.0f, "");
                desk_reset();
                desk_scene(0);
                desk_current = 0;
                bn_net(SBW_ONLINE, NULL);
                bn_wait(0.5);
                PICTURE("start");
                bn_type("eiz");
                bn_wait(0.2);
                PICTURE("start-typed");
                bn_close();
            }
        }
}

/* ---- the hands of an instructor, counted ------------------------------------------------------ */

static int clicks, keys;

static void begin_task(void)
{
    bn_wait(0.6);
    clicks = keys = 0;
}

static void click_at(float x, float y)
{
    clicks++;
    bn_move(x, y);
    bn_wait(0.5);
    bn_click(x, y);
    bn_wait(0.5);
}

/* The nth text that is this, in this part of the window. */
static int text_in(const char *z, float x0, float y0, float x1, float y1, bn_text *out)
{
    int i;
    for (i = 0; bn_find(z, 1, i, out); i++)
        if (out->r.x >= x0 && out->r.x < x1 && out->r.y >= y0 && out->r.y < y1)
            return 1;
    return 0;
}

static void press_in(const char *z, float x0, float y0, float x1, float y1)
{
    bn_text x;
    const int ok = text_in(z, x0, y0, x1, y1, &x);
    if (!ok)
        printf("no \"%s\" to press in %.0f,%.0f to %.0f,%.0f\n", z, (double)x0, (double)y0, (double)x1, (double)y1);
    CHECK(ok);
    if (ok)
        click_at(x.r.x + x.r.w / 2.0f, x.r.y + x.r.h / 2.0f);
}

#define LIST_W 300.0f
static struct nk_rect all_of(void) { return bn_window(); }
static void press_bar(const char *z) { press_in(z, 0.0f, 0.0f, all_of().w, 40.0f); }
static void press_row(const char *z) { press_in(z, 0.0f, 40.0f, LIST_W, all_of().h - 40.0f); }
static void press_panel(const char *z) { press_in(z, all_of().w - 300.0f, 40.0f, all_of().w, all_of().h - 40.0f); }
static void press_map(const char *z) { press_in(z, LIST_W, 40.0f, all_of().w, all_of().h - 40.0f); }

static void types(const char *z)
{
    keys += (int)strlen(z);
    bn_type(z);
    bn_wait(0.3);
}

static void key(int k)
{
    keys++;
    bn_key(k);
    bn_wait(0.6);
}

static void chord(int c, int mods)
{
    keys++;
    bn_chord(c, mods);
    bn_wait(0.3);
}

/* It took no more than that. now: what it took before there were several airports, or what was promised where that was not possible. */
static void took(char task, const char *what, int c, int k)
{
    if (getenv("SBXUI_COUNT") != NULL || clicks > c || keys > k)
        printf("%c  %-46s %d clicks %2d keys, at most %d/%d  %s\n", task, what, clicks, keys, c, k, desk_last());
    CHECK(clicks <= c && keys <= k);
}

/* ---- the first minute -------------------------------------------------------------------------- */

static void nothing_yet(const char *last, int files)
{
    bn_open(1360, 800, 1.0f, "");
    sbw_conf_set(bn_w, CTL_CONF_AIRPORT, last);
    desk_reset();
    desk_scene(0);
    desk_sessions = 0;
    desk_current = 0;
    if (!files)
        desk_files = 0;
    bn_net(SBW_ONLINE, NULL);
    bn_wait(0.8);
}

/* From the form that is open to the first aircraft that moves. */
static void first_aircraft(const char *runway)
{
    char cs[16], err[200] = "";
    CHECK(tab()->side == SIDE_ADD && tab()->add_how == ADD_STAND && tab()->apt != NULL);
    shot("first-form");
    desk_fly(1.0);
    CHECK(sbx_sim_set_airport(desk_sim(), tab()->apt, err, sizeof err) == 0);
    bn_wait(0.5);
    press_panel(T(gui_sweatbox_add_add));
    bn_wait(1.0);
    CHECK(desk_nac == 1 && ctl_sel(tab()) != NULL && tab()->side == SIDE_AIRCRAFT);
    if (desk_nac != 1 || ctl_sel(tab()) == NULL)
        return;
    snprintf(cs, sizeof cs, "%s", desk_ac[0].callsign);
    press_panel(bn_ask(T(gui_sweatbox_action_taxi)));
    shot("taxi-first");
    press_map(runway);
    press_in(T(gui_sweatbox_control_send), all_of().w - 120.0f, all_of().h - 40.0f, all_of().w, all_of().h);
    CHECK(strstr(desk_last(), ": taxi ") != NULL && strncmp(desk_last(), cs, strlen(cs)) == 0);
    bn_wait(3.0);
    CHECK(desk_find(cs) != NULL && desk_find(cs)->gs_kt > 0);
}

static void first_minute(void)
{
    nothing_yet("EIZZ", 1);
    CHECK(bn_sees(T(gui_sweatbox_place_start_title)) && sbw_focused(bn_w) == EDIT_PLACE);
    begin_task();
    press_in(T(gui_sweatbox_desk_start), 900.0f, 100.0f, 1100.0f, 260.0f);
    first_aircraft("28R");
    took('a', "from nothing to the first aircraft that moves", 5, 0);
    bn_close();

    nothing_yet("EIZZ", 1);
    begin_task();
    types("eizz");
    key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "airport EIZZ") == 0);
    first_aircraft("28R");
    took('a', "the same, and the airport is typed", 4, 5);
    bn_close();
}

/* ---- airports of the world ------------------------------------------------------------------------ */

static const sbxc_view *view(void) { return sbxc_get(sbw_box(bn_w)); }
static const sbxc_airport *at_code(const char *icao) { return sbxc_airport_of(sbw_box(bn_w), icao); }
static int merrow(void) { return at_code("ZZMA") != NULL && at_code("ZZMA")->file != NULL; }

/* The field of the first page, and Enter. */
static void from_the_world(void)
{
    const bn_text none = {{0, 0, 0, 0}, {0, 0, 0, 0}, "", {0, 0, 0, 0}};
    bn_text at = none;
    int i;
    /* a server without them says who can add them */
    nothing_yet("", 0);
    CHECK(bn_says(T(gui_sweatbox_place_start_library)));
    desk_source.state = V2_SBX_SOURCE_OFF;
    desk_tell();
    bn_wait(0.5);
    CHECK(bn_says(T(gui_sweatbox_place_source_off)));
    types("merr");
    bn_wait(0.8);
    CHECK(!bn_sees(T(gui_sweatbox_place_guess)) && bn_sees(T(gui_sweatbox_place_none))); /* there is nobody to ask */
    CHECK(bn_says(T(gui_sweatbox_place_source_off)));
    shot("start-source-off");
    /* they come: how much of them is there */
    desk_source.state = V2_SBX_SOURCE_COMING;
    desk_source.percent = 42;
    desk_tell();
    bn_wait(0.5);
    CHECK(bn_says(bn_fill(T(gui_sweatbox_place_source_coming), 42)));
    shot("start-source-coming");
    i = desk_finds();
    desk_source.state = V2_SBX_SOURCE_READY;
    desk_tell();
    bn_wait(4.0); /* and what is typed is looked for again without a key */
    CHECK(desk_finds() > i && text_in("Merrow Field", 300.0f, 150.0f, 1000.0f, 500.0f, &at));
    bn_close();
    nothing_yet("", 0);
    desk_source.state = V2_SBX_SOURCE_READY;
    desk_tell();
    bn_wait(0.5);
    CHECK(bn_says(T(gui_sweatbox_place_start_text)));
    begin_task();
    types("merr"); /* by its name */
    bn_wait(0.8);
    CHECK(text_in("Merrow Field", 300.0f, 150.0f, 1000.0f, 500.0f, &at));
    shot("start-world");
    i = desk_finds();
    bn_wait(5.0);
    CHECK(desk_finds() == i); /* it has its answer */
    key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "airport ZZMA") == 0);
    bn_wait(1.0);
    CHECK(merrow());
    if (!merrow())
        return;
    CHECK(at_code("ZZMA")->r.source == V2_SBX_FROM_SERVER && strcmp(tab()->icao, "ZZMA") == 0);
    first_aircraft("27");
    took('a', "the same, the server's library does not have the airport", 4, 5);
    bn_close();
}

/* ---- to another airport ----------------------------------------------------------------------------- */

static int is_at(const char *icao)
{
    const sbx_apt *a = tab()->apt;
    return strcmp(tab()->ground.at, icao) == 0 && strcmp(tab()->icao, icao) == 0 && a != NULL && strcmp(a->icao, icao) == 0 && bn_sees(icao);
}

/* The middle of that airport is in the map's part of the window. */
static int in_view(const char *icao)
{
    const sbv_view *v = sbc_view(tab()->c);
    const sbxc_airport *a = at_code(icao);
    double x, y;
    sbx_pt p;
    if (a == NULL)
        return 0;
    p.lat = a->r.lat_e7 / 1e7;
    p.lon = a->r.lon_e7 / 1e7;
    sbv_screen(v, sbc_xy(tab()->c, p), &x, &y);
    return x > (double)v->x && x < (double)(v->x + v->w) && y > (double)v->y && y < (double)(v->y + v->h);
}

static void to_another(void)
{
    bn_text x;
    int n;
    scene(1360, 800, 1, 16);
    CHECK(is_at("EIZZ"));
    begin_task();
    chord('K', GK_MOD_CMD);
    CHECK(tab()->menu == MENU_PLACES && sbw_focused(bn_w) == EDIT_PLACE);
    types("eiza");
    CHECK(bn_sees(T(gui_sweatbox_place_guess))); /* four letters: the server may have it, or somebody's X-Plane */
    key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "airport EIZA") == 0);
    took('v', "go to another airport and work it", 0, 6);
    bn_wait(1.0);
    CHECK(tab()->menu == MENU_SHUT && view()->nairports == 2 && is_at("EIZA") && in_view("EIZA") && !in_view("EIZZ"));
    CHECK(tab()->side == SIDE_AIRCRAFT); /* there are aircraft in the session: the form is not opened */
    shot("another");

    /* one that the session has: nobody has to be asked */
    n = desk_sent();
    begin_task();
    press_bar("EIZA");
    press_map("EIZZ");
    took('v', "to one of the session", 2, 0);
    CHECK(is_at("EIZZ") && in_view("EIZZ") && desk_sent() == n + 1 && strcmp(desk_last(), "center EIZZ") == 0); /* where the map is */

    /* only to look: it runs by itself, until somebody says "Work here" */
    bn_chord('K', GK_MOD_CMD);
    bn_type("eizb");
    bn_hold(NK_KEY_SHIFT, 1);
    bn_key(NK_KEY_ENTER);
    bn_hold(NK_KEY_SHIFT, 0);
    bn_wait(1.0);
    CHECK(strcmp(desk_last(), "center EIZB") == 0 && is_at("EIZB") && !at_code("EIZB")->r.worked);
    shot("looked-at");
    CHECK(bn_click_on(T(gui_sweatbox_place_work_here)));
    bn_wait(0.5);
    CHECK(strcmp(desk_last(), "airport EIZB") == 0 && at_code("EIZB")->r.worked && !bn_sees(T(gui_sweatbox_place_work_here)));
    /* and back to that: below the list */
    bn_chord('K', GK_MOD_CMD);
    bn_wait(0.5);
    CHECK(bn_click_on(bn_fill(T(gui_sweatbox_place_let_alone), "EIZB")));
    bn_wait(0.5);
    CHECK(strcmp(desk_last(), "airport EIZB off") == 0 && !at_code("EIZB")->r.worked && is_at("EIZB"));
    bn_chord('K', GK_MOD_CMD);
    bn_wait(0.5);
    CHECK(bn_sees(bn_fill(T(gui_sweatbox_place_work), "EIZB")) && bn_sees(T(gui_sweatbox_place_alone)) == (at_code("EIZB")->r.aircraft == 0));
    /* all of it */
    CHECK(bn_click_on(T(gui_sweatbox_place_whole)));
    bn_wait(1.0);
    shot("whole-by-hand");
    CHECK(tab()->menu == MENU_SHUT && in_view("EIZZ") && in_view("EIZA"));

    /* the arrows, Esc and a click beside it */
    bn_chord('K', GK_MOD_CMD);
    bn_key(NK_KEY_DOWN);
    bn_key(NK_KEY_DOWN);
    bn_key(NK_KEY_UP);
    CHECK(tab()->places.on == 0);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(tab()->menu == MENU_SHUT && is_at("EIZZ"));
    n = desk_sent();
    bn_chord('K', GK_MOD_CMD);
    bn_chord(GK_ESC, 0);
    CHECK(tab()->menu == MENU_SHUT && sbw_focused(bn_w) != EDIT_PLACE);
    bn_chord('K', GK_MOD_CMD);
    bn_wait(0.5);
    CHECK(bn_find(T(gui_sweatbox_control_pause), 1, 0, &x));
    bn_click(x.r.x + 3.0f, x.r.y + 5.0f);
    CHECK(tab()->menu == MENU_SHUT && desk_sent() == n);
    /* what is neither known nor a code: it stays open, and nothing is sent */
    bn_chord('K', GK_MOD_CMD);
    bn_type("no such place");
    bn_key(NK_KEY_ENTER);
    CHECK(tab()->menu == MENU_PLACES && desk_sent() == n && bn_sees(T(gui_sweatbox_place_none)));
    bn_chord(GK_ESC, 0);
    /* typed into the command field: the map goes there as well */
    bn_type("airport eizc");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    CHECK(is_at("EIZC") && in_view("EIZC"));
    /* refused: the map stays where it is, and the reason is said */
    desk_refuse("airport", "This session has all the airports it can have.");
    bn_chord('K', GK_MOD_CMD);
    bn_type("eizd");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    CHECK(is_at("EIZC") && bn_sees("This session has all the airports it can have.") && tab()->ground.go[0] == '\0');
    bn_close();
}

/* Nobody has it: the map does not wait for ever, and the airport is said to have no layout. */
static void nobody_has_it(void)
{
    scene(1360, 800, 1, 6);
    bn_chord('K', GK_MOD_CMD);
    bn_type("qqqq");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    CHECK(strcmp(desk_last(), "airport QQQQ") == 0 && is_at("EIZZ") && tab()->toast_on);
    bn_close();
}

/* The map is moved to another airport by hand: the button says which one it is, and the server hears of it, once and in silence. */
static void look_there(void)
{
    int n, lines;
    scene(1360, 800, 3, 12);
    desk_more[0].r.worked = 1;
    desk_tell();
    bn_wait(1.0);
    n = desk_sent();
    lines = tab()->nhist;
    sbc_look(tab()->c, desk_at_no(1, 0, 0), 4.0);
    bn_wait(0.3);
    CHECK(is_at("EIZA") && desk_sent() == n); /* it may go on */
    bn_wait(0.6);
    CHECK(desk_sent() == n + 1 && strcmp(desk_last(), "center EIZA") == 0);
    bn_wait(2.0);
    CHECK(desk_sent() == n + 1 && tab()->nhist == lines && !bn_sees("center EIZA")); /* it is no part of the conversation */
    /* from far away it is no airport that somebody looks at */
    sbc_look(tab()->c, desk_at_no(2, 0, 0), 120.0);
    bn_wait(1.5);
    CHECK(desk_sent() == n + 1);
    bn_close();
}

/* From the whole session: a double click on its ring. One whose layout is still to come is on the map already. */
static void by_its_ring(void)
{
    const sbx_apt *late = desk_apt_no(6);
    const sbx_pt at = desk_at_no(6, 0, 0);
    int i;
    scene(1360, 800, 4, 20);
    CHECK(desk_add(late->icao, NULL, 1) != NULL);
    desk_more[desk_nmore - 1].r.lat_e7 = (int32_t)(at.lat * 1e7);
    desk_more[desk_nmore - 1].r.lon_e7 = (int32_t)(at.lon * 1e7);
    desk_tell();
    bn_wait(1.0);
    for (i = 0; i < 2; i++) {
        const char *icao = i ? late->icao : "EIZC";
        const sbx_pt p = i ? at : desk_at_no(3, 0, 0);
        double x, y;
        bn_chord('K', GK_MOD_CMD);
        bn_wait(0.5);
        CHECK(bn_click_on(T(gui_sweatbox_place_whole)));
        bn_wait(1.0);
        sbv_screen(sbc_view(tab()->c), sbc_xy(tab()->c, p), &x, &y);
        CHECK(sbc_is_ring(tab()->c, icao) && sbc_ring_at(tab()->c, (float)x, (float)y) != NULL);
        bn_click((float)x, (float)y);
        bn_click((float)x, (float)y);
        bn_wait(1.5);
        CHECK(strcmp(tab()->ground.at, icao) == 0 && in_view(icao));
        if (i == 0)
            CHECK(is_at("EIZC") && strcmp(desk_last(), "center EIZC") == 0);
    }
    CHECK(tab()->apt == NULL && sbc_is_ring(tab()->c, late->icao) && bn_cut_text() == 0);
    shot("to-come");
    CHECK(desk_add(late->icao, late, 1) != NULL);
    desk_tell();
    bn_wait(1.0);
    CHECK(is_at(late->icao) && !sbc_is_ring(tab()->c, late->icao) && bn_sees("28R") && in_view(late->icao));
    CHECK(sbc_view(tab()->c)->ppf > 0.03); /* all of it, and no more */
    bn_close();
}

/* ---- who, and where ---------------------------------------------------------------------------------- */

static void aircraft_everywhere(void)
{
    const v2_sbx_aircraft *a;
    bn_text x;
    char was[8];
    int i, away = 0;
    scene(1360, 900, 5, 50);
    /* who waits is on top, wherever that is; the code is at the right of the row */
    for (i = 0; i < (int)tab()->list.n && tab()->list.row[i].group == SCT_WAITING; i++)
        away += strcmp(ctl_airport_of(tab(), &tab()->list.row[i].ac), "EIZZ") != 0;
    CHECK(away > 2);
    for (; i < (int)tab()->list.n; i++)
        CHECK(tab()->list.row[i].group != SCT_WAITING);
    CHECK(text_in("EIZA", 200.0f, 90.0f, LIST_W, 860.0f, &x) && x.r.x + x.r.w <= LIST_W - 12.0f + 1.0f);
    CHECK(text_in(bn_fill(T(gui_sweatbox_list_to), "EIZA"), 150.0f, 90.0f, LIST_W, 860.0f, &x));
    /* the next one that waits, and the map is where it is */
    begin_task();
    chord(GK_F1 + 1, 0);
    bn_wait(1.0);
    a = ctl_sel(tab());
    shot("f2");
    CHECK(a != NULL && sct_waits(a) == V2_SBX_WAITS_YOU && in_view(ctl_airport_of(tab(), a)) && is_at(ctl_airport_of(tab(), a)));
    took('q', "who waits", 0, 1);
    for (i = 0, away = 0; i < 12; i++) {
        snprintf(was, sizeof was, "%s", tab()->ground.at);
        bn_chord(GK_F1 + 1, 0);
        bn_wait(1.0);
        a = ctl_sel(tab());
        CHECK(a != NULL && is_at(ctl_airport_of(tab(), a)) && in_view(tab()->icao));
        away += strcmp(was, tab()->ground.at) != 0;
    }
    CHECK(away > 2);
    bn_chord(GK_ESC, 0);
    /* round the airports that are worked */
    begin_task();
    snprintf(was, sizeof was, "%s", tab()->ground.at);
    chord(GK_F1 + 2, 0);
    bn_wait(1.0);
    CHECK(strcmp(was, tab()->ground.at) != 0 && in_view(tab()->ground.at) && at_code(tab()->ground.at)->r.worked);
    took('y', "to the next airport", 0, 1);
    for (i = 0; i < 6 && strcmp(was, tab()->ground.at) != 0; i++) {
        bn_chord(GK_F1 + 2, 0);
        bn_wait(0.8);
        CHECK(at_code(tab()->ground.at)->r.worked || at_code(tab()->ground.at)->r.primary);
    }
    CHECK(i < 6);
    /* one of fifty, by its name: selected, and seen */
    begin_task();
    chord('F', GK_MOD_CMD);
    types("tst146");
    press_row("TST146");
    bn_wait(1.0);
    a = ctl_sel(tab());
    shot("found");
    CHECK(a != NULL && strcmp(a->callsign, "TST146") == 0 && is_at("EIZA"));
    took('p', "find one of 50", 1, 8);
    bn_chord(GK_ESC, 0);
    /* only those of one airport */
    bn_chord('F', GK_MOD_CMD);
    bn_type("eizb");
    bn_wait(0.5);
    for (i = 0; i < (int)tab()->list.n; i++)
        CHECK(strcmp(tab()->list.row[i].ac.at, "EIZB") == 0);
    CHECK(tab()->list.n == 10);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_key(NK_KEY_BACKSPACE);
    bn_chord(GK_ESC, 0);
    /* in the order of the airports */
    bn_click(273.0f, 60.0f);
    CHECK(tab()->menu == MENU_SORT && bn_click_on(T(gui_sweatbox_menu_by_airport)));
    bn_wait(0.3);
    CHECK(tab()->list.by == SCT_BY_AIRPORT && tab()->list.n == 50);
    for (i = 1; i < (int)tab()->list.n; i++)
        CHECK(strcmp(ctl_airport_of(tab(), &tab()->list.row[i - 1].ac), ctl_airport_of(tab(), &tab()->list.row[i].ac)) <= 0);
    shot("by-airport");
    CHECK(bn_cut_text() == 0);
    bn_close();
    /* with one airport nothing of that is there */
    scene(1360, 900, 1, 16);
    bn_click(273.0f, 60.0f);
    CHECK(tab()->menu == MENU_SORT && !bn_sees(T(gui_sweatbox_menu_by_airport)));
    bn_chord(GK_ESC, 0);
    CHECK(!text_in("EIZZ", 0.0f, 90.0f, LIST_W, 860.0f, &x));
    bn_close();
}

static void shut_form(void)
{
    int i;
    for (i = 0; i < 3 && tab()->side == SIDE_ADD; i++)
        bn_chord(GK_ESC, 0);
    CHECK(tab()->side != SIDE_ADD);
}

/* ---- new aircraft, at any of them --------------------------------------------------------------------- */

static void adding(void)
{
    bn_text x;
    char z[60];
    int n;
    scene(1360, 800, 1, 16);
    bn_click_on(T(gui_sweatbox_control_add));
    bn_wait(0.5);
    CHECK(tab()->side == SIDE_ADD && !text_in(T(gui_sweatbox_add_airport), 1060.0f, 40.0f, 1360.0f, 700.0f, &x)); /* one: nothing to choose */
    bn_close();

    scene(1360, 800, 5, 30);
    begin_task();
    press_bar(T(gui_sweatbox_control_add));
    press_panel(T(gui_sweatbox_add_on_final));
    CHECK(sba_first(&tab()->add, tab()->apt, tab()->v->ac, tab()->v->nac) < 25.0);
    press_panel(T(gui_sweatbox_add_add));
    took('w', "add an arrival, at the airport of the map", 3, 0);
    CHECK(strncmp(desk_last(), "add ", 4) == 0 && strstr(desk_last(), "eizz/28r") != NULL);
    shut_form();
    begin_task();
    press_bar(T(gui_sweatbox_control_add));
    shot("add-which");
    press_panel("EIZZ");
    press_panel("EIZC");
    press_panel(T(gui_sweatbox_add_on_final));
    shot("add-elsewhere");
    CHECK(sba_first(&tab()->add, tab()->apt, tab()->v->ac, tab()->v->nac) < 25.0); /* behind the last one of this airport, not of another */
    n = desk_sent();
    press_panel(T(gui_sweatbox_add_add));
    took('w', "add an arrival at another one", 5, 0);
    CHECK(desk_sent() == n + 1 && strncmp(desk_last(), "add ", 4) == 0 && strstr(desk_last(), "eizc/28r") != NULL);
    /* the map is there now: a stand that is clicked is one of that airport */
    CHECK(is_at("EIZC") && in_view("EIZC"));
    bn_click_on(T(gui_sweatbox_add_on_stand));
    bn_wait(0.5);
    {
        const sbx_surface *k = &tab()->apt->s[sbx_apt_find(tab()->apt, SBX_PARKING, "104", NULL)];
        double px, py;
        sbv_screen(sbc_view(tab()->c), sbc_xy(tab()->c, k->pt[0]), &px, &py);
        bn_click((float)px, (float)py);
        bn_wait(0.5);
        CHECK(strstr(desk_last(), "@eizc/104") != NULL || strcmp(tab()->add.stand, "104") == 0);
    }
    shut_form();
    /* typed */
    ctl_select(tab(), 0, 0);
    begin_task();
    types("add i l j eiza/28r 8");
    key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "add i l j eiza/28r 8") == 0);
    took('w', "typed", 0, 21);
    /* one that the session does not have yet: it is asked for, and the form waits */
    bn_click_on(T(gui_sweatbox_control_add));
    bn_wait(0.5);
    CHECK(bn_find(tab()->icao, 1, bn_count(tab()->icao) - 1, &x));
    press_panel(tab()->icao);
    bn_type("eize");
    bn_wait(0.3);
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    CHECK(strcmp(desk_last(), "airport EIZE") == 0 && at_code("EIZE") != NULL && tab()->side == SIDE_ADD && is_at("EIZE"));
    shot("add-new-airport");
    bn_close();

    scene(1360, 800, 1, 16); /* three arrivals behind each other */
    begin_task();
    press_bar(T(gui_sweatbox_control_add));
    press_panel("1");
    press_panel("3");
    n = desk_sent();
    (void)text_snprintf(z, sizeof z, TN(gui_sweatbox_add_add_many, 3), 3);
    press_panel(z);
    took('s', "three arrivals behind each other", 4, 0);
    bn_wait(1.0);
    CHECK(desk_sent() == n + 3);
    begin_task();
    press_bar(bn_fill(T(gui_sweatbox_control_back), 30));
    took('r', "back 30 seconds", 1, 0);
    CHECK(strcmp(desk_last(), "back 30") == 0);
    bn_close();
}

/* ---- the ground, counted ------------------------------------------------------------------------------- */

static int comes_to(const char *cs, int st, double most)
{
    const double end = bn_now + most;
    const v2_sbx_aircraft *a;
    while (((a = desk_find(cs)) == NULL || a->st != st) && bn_now < end)
        bn_frames(6);
    CHECK(a != NULL && a->st == st);
    bn_wait(0.5);
    return a != NULL && a->st == st;
}

static void press_place(double e, double n, int button)
{
    double x, y;
    sbv_screen(sbc_view(tab()->c), sbc_xy(tab()->c, desk_at(e, n)), &x, &y);
    if (button == 0) {
        click_at((float)x, (float)y);
        return;
    }
    clicks++;
    bn_move((float)x, (float)y);
    bn_wait(0.5);
    bn_press(1, 1);
    bn_frames(1);
    bn_press(1, 0);
    bn_wait(0.5);
}

static void on_the_ground(void)
{
    char cs[16];
    scene(1360, 860, 1, 0);
    desk_fly(4.0);
    bn_wait(0.5);
    CHECK(sbx_sim_command(desk_sim(), 0, "add i l j @104 A320", NULL, NULL) == 0);
    bn_wait(1.0);
    CHECK(desk_nac == 1);
    snprintf(cs, sizeof cs, "%s", desk_ac[0].callsign);
    begin_task();
    press_row(cs);
    press_panel(bn_ask(T(gui_sweatbox_action_push)));
    { /* 150 ft from where it will stand, on the side where its nose is to be */
        const double side = fabs(sbx_angle(tab()->plan.nose, 0.0)) < 90.0 ? tab()->plan.nose : tab()->plan.nose + 180.0;
        double x, y;
        sbv_screen(sbc_view(tab()->c), sbc_xy(tab()->c, sbx_offset(tab()->plan.pt[tab()->plan.npt - 1u], sbx_norm360(side), 150.0 / 6076.12)), &x, &y);
        click_at((float)x, (float)y);
    }
    key(NK_KEY_ENTER);
    CHECK(strstr(desk_last(), ": push k ") != NULL);
    took('b', "push back, facing a way", 3, 1);
    CHECK(comes_to(cs, SBX_ST_HOLD, 90.0));
    bn_chord(GK_ESC, 0);
    begin_task();
    press_row(cs);
    press_panel(bn_ask(T(gui_sweatbox_action_taxi)));
    shot("taxi-hold");
    press_map("10R");
    press_place(-2000.0, -1900.0, 1); /* on B */
    key(NK_KEY_ENTER);
    CHECK(strstr(desk_last(), ": taxi ") != NULL && strstr(desk_last(), " hs b") != NULL);
    took('c', "taxi, hold short", 4, 1);
    bn_type("taxi 28r");
    bn_key(NK_KEY_ENTER);
    CHECK(comes_to(cs, SBX_ST_HOLD_SHORT, 200.0));
    bn_chord(GK_ESC, 0);
    begin_task();
    {
        bn_text x;
        int i, hit = 0;
        for (i = 0; !hit && bn_find("", 0, i, &x); i++) /* its button in the list, whatever runway it is */
            hit = x.r.x < LIST_W && x.r.y > 90.0f && bn_like(x.text, bn_fill(T(gui_sweatbox_action_cross_runway), "*"));
        shot("cross");
        CHECK(hit);
        if (hit)
            click_at(x.r.x + x.r.w / 2.0f, x.r.y + x.r.h / 2.0f);
    }
    CHECK(strstr(desk_last(), ": cross ") != NULL);
    took('c', "cross", 1, 0);
    bn_close();
}

/* ---- everything has a place --------------------------------------------------------------------------- */

enum { IN_BAR, IN_BACK, IN_SESSION, IN_SORT, IN_MAP, IN_PAGE, IN_PAGE_SCENARIOS, IN_PAGE_SAVED, IN_FILE_AIRPORT, IN_FILE_SCENARIO };

/* What the tabs, the row under them, the menus and the pages had when the session had one airport, and where it is. */
static void everything(void)
{
    static const struct {
        int where;
        text_ref what;
        int asks; /* with an ellipsis */
    } V[] = {
        {IN_BAR, TR(gui_sweatbox_control_pause), 0},
        {IN_BAR, TR(gui_sweatbox_control_add), 0},
        {IN_BAR, TR(gui_sweatbox_control_session), 0},
        {IN_MAP, TR(gui_sweatbox_map_fit_airport), 0},
        {IN_MAP, TR(gui_sweatbox_map_fit_all), 0},
        {IN_MAP, TR(gui_sweatbox_navigation_layers), 0},
        {IN_MAP, TR(gui_sweatbox_control_send), 0},
        {IN_BACK, TR(gui_sweatbox_menu_back), 0},
        {IN_BACK, TR(gui_sweatbox_menu_forward), 0},
        {IN_SORT, TR(gui_sweatbox_menu_by_situation), 0},
        {IN_SORT, TR(gui_sweatbox_menu_by_callsign), 0},
        {IN_SORT, TR(gui_sweatbox_menu_by_altitude), 0},
        {IN_SORT, TR(gui_sweatbox_menu_by_speed), 0},
        {IN_SORT, TR(gui_sweatbox_menu_by_type), 0},
        {IN_SESSION, TR(gui_sweatbox_desk_nav_sessions), 0},
        {IN_SESSION, TR(gui_sweatbox_desk_nav_scenarios), 0},
        {IN_SESSION, TR(gui_sweatbox_desk_nav_saved), 0},
        {IN_SESSION, TR(gui_sweatbox_menu_save), 0},
        {IN_SESSION, TR(gui_sweatbox_desk_nav_navdata), 0},
        {IN_SESSION, TR(gui_sweatbox_desk_nav_settings), 0},
        {IN_SESSION, TR(gui_sweatbox_desk_nav_commands), 0},
        {IN_SESSION, TR(gui_sweatbox_menu_help), 0},
        {IN_SESSION, TR(gui_sweatbox_tab_scenario), 0}, /* the two other tabs */
        {IN_SESSION, TR(gui_sweatbox_tab_airport), 0},
        {IN_PAGE, TR(gui_sweatbox_desk_sessions_new), 0},
        {IN_PAGE, TR(gui_sweatbox_desk_sessions_leave), 0},
        {IN_PAGE, TR(gui_sweatbox_desk_sessions_close), 1},
        {IN_PAGE, TR(gui_sweatbox_desk_sessions_delete_all), 1},
        {IN_PAGE_SCENARIOS, TR(gui_sweatbox_desk_from_file), 1},
        {IN_PAGE_SCENARIOS, TR(gui_sweatbox_desk_edit), 0},
        {IN_PAGE_SCENARIOS, TR(gui_sweatbox_desk_delete), 0},
        {IN_PAGE_SAVED, TR(gui_sweatbox_desk_saved_save), 0},
        {IN_FILE_AIRPORT, TR(gui_edit_menu_new), 0},
        {IN_FILE_AIRPORT, TR(gui_xplane_menu), 0},
        {IN_FILE_AIRPORT, TR(gui_edit_menu_open), 0},        /* the page Airports: from a file, */
        {IN_FILE_AIRPORT, TR(gui_edit_menu_open_server), 0}, /* change, */
        {IN_FILE_AIRPORT, TR(gui_edit_menu_use), 0},         /* use, */
        {IN_FILE_AIRPORT, TR(gui_edit_menu_delete), 0},      /* delete */
        {IN_FILE_AIRPORT, TR(gui_edit_menu_save_server), 0},
        {IN_FILE_AIRPORT, TR(gui_edit_menu_save_as), 0},
        {IN_FILE_AIRPORT, TR(gui_edit_menu_export), 0},
        {IN_FILE_SCENARIO, TR(gui_edit_menu_new), 0},
        {IN_FILE_SCENARIO, TR(gui_edit_menu_open), 0},
        {IN_FILE_SCENARIO, TR(gui_edit_menu_open_server), 0},
        {IN_FILE_SCENARIO, TR(gui_edit_menu_use), 0},
        {IN_FILE_SCENARIO, TR(gui_edit_menu_save_server), 0},
        {IN_FILE_SCENARIO, TR(gui_edit_menu_save_as), 0},
        {IN_FILE_SCENARIO, TR(gui_edit_menu_export), 0},
    };
    int where = -1;
    size_t i;
    scene(1360, 800, 1, 16);
    for (i = 0; i < sizeof V / sizeof V[0]; i++) {
        const char *z = text_get(text_lang_now, V[i].what);
        if (V[i].where != where) {
            struct nk_rect b[12];
            if (sbw_tab_shown(bn_w) != SBW_CONTROL)
                bn_control();
            bn_chord(GK_ESC, 0);
            bn_chord(GK_ESC, 0);
            bn_chord(GK_ESC, 0);
            CHECK(tab()->menu == MENU_SHUT && tab()->desk == DESK_SHUT);
            where = V[i].where;
            switch (where) {
            case IN_BACK:
                CHECK(bn_boxes(nk_rect(0, 0, 1360.0f, 40.0f), b, 12) == 7);
                bn_click(b[4].x + b[4].w / 2.0f, 20.0f);
                break;
            case IN_SORT: bn_click(273.0f, 60.0f); break;
            case IN_SESSION: bn_click_on(T(gui_sweatbox_control_session)); break;
            case IN_PAGE: bn_chord('D', GK_MOD_CMD); break;
            case IN_PAGE_SCENARIOS:
                bn_chord('D', GK_MOD_CMD);
                bn_click_on(T(gui_sweatbox_desk_nav_scenarios));
                bn_wait(0.5);
                CHECK(bn_click_on("EIZZ easy")); /* what can be done with one is in its row */
                break;
            case IN_PAGE_SAVED:
                bn_chord('D', GK_MOD_CMD);
                bn_click_on(T(gui_sweatbox_desk_nav_saved));
                break;
            case IN_FILE_AIRPORT: bn_chord('3', GK_MOD_CMD); break;
            case IN_FILE_SCENARIO: bn_chord('2', GK_MOD_CMD); break;
            default: break;
            }
            bn_wait(0.5);
            if (where == IN_FILE_AIRPORT || where == IN_FILE_SCENARIO) {
                CHECK(bn_click_on(T(gui_edit_bar_file)));
                bn_wait(0.3);
            }
        }
        if (!bn_sees(V[i].asks ? bn_ask(z) : z))
            printf("no \"%s\" at place %d\n", z, where);
        CHECK(bn_sees(V[i].asks ? bn_ask(z) : z));
    }
    bn_close();
}

/* ---- the editors, from there --------------------------------------------------------------------------- */

/* Is z in it? */
static int has(const char *p, size_t n, const char *z)
{
    const size_t len = strlen(z);
    size_t i;
    for (i = 0; i + len <= n; i++)
        if (memcmp(p + i, z, len) == 0)
            return 1;
    return 0;
}

static const ape *drawn(void) { return sbx_apt_model(sbw_tab_state(bn_w, SBW_AIRPORT)); }

static void editors(void)
{
    char z[200];
    size_t n = 0;
    const char *p;
    int sent;
    uint32_t gen;
    scene(1360, 860, 3, 1); /* one aircraft, at the first of them */
    bn_chord('K', GK_MOD_CMD);
    bn_type("eiza");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    CHECK(is_at("EIZA"));
    begin_task();
    press_bar(T(gui_sweatbox_control_session));
    press_in(T(gui_sweatbox_tab_airport), 1000.0f, 40.0f, 1360.0f, 700.0f);
    took('z', "open an editor", 2, 0);
    bn_wait(0.5);
    CHECK(sbw_tab_shown(bn_w) == SBW_AIRPORT && strcmp(drawn()->now.d.icao, "EIZA") == 0); /* the one that the map is at */
    shot("editor-of-it");
    bn_control();
    bn_wait(0.5);
    begin_task();
    chord('3', GK_MOD_CMD);
    CHECK(sbw_tab_shown(bn_w) == SBW_AIRPORT);
    took('z', "the same by its key", 0, 1);
    /* changed and saved: the session goes on with what it had, unless somebody says so */
    CHECK(bn_click_on(T(gui_airport_panel_airport)));
    CHECK(bn_click_on(drawn()->now.d.name));
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("Changed Field");
    bn_chord('S', GK_MOD_CMD);
    bn_wait(0.7);
    shot("editor-saved");
    CHECK(sbw_modal(bn_w) && bn_sees(T(gui_edit_server_use_now_title)));
    p = desk_shelf(V2_SBX_F_AIRPORT, "EIZA", &n);
    CHECK(p != NULL && has(p, n, "Changed Field"));
    shot("editor-use-now");
    CHECK(bn_cut_text() == 0);
    gen = at_code("EIZA")->gen;
    CHECK(bn_click_on(T(gui_edit_server_use_now)));
    bn_wait(1.0);
    CHECK(strcmp(desk_line(-1), "airport EIZA") == 0 && at_code("EIZA")->gen != gen && sbw_tab_shown(bn_w) == SBW_CONTROL);
    CHECK(is_at("EIZA") && strcmp(ctl_airport_name(tab(), "EIZA"), "Changed Field") == 0);
    /* deleted on the server, once somebody said yes */
    bn_chord('3', GK_MOD_CMD);
    bn_wait(0.5);
    CHECK(bn_click_on(T(gui_edit_bar_file)));
    bn_wait(0.5);
    CHECK(bn_click_on(T(gui_edit_menu_delete)));
    bn_wait(0.5);
    CHECK(sbw_modal(bn_w) && bn_sees(T(gui_sweatbox_desk_remove_title)));
    sent = desk_sent();
    CHECK(bn_click_on(T(gui_sweatbox_desk_remove_no)));
    bn_wait(0.3);
    CHECK(desk_sent() == sent && desk_shelf(V2_SBX_F_AIRPORT, "EIZA", &n) != NULL);
    CHECK(bn_click_on(T(gui_edit_bar_file)));
    bn_wait(0.5);
    CHECK(bn_click_on(T(gui_edit_menu_delete)));
    bn_wait(0.5);
    CHECK(bn_click_on(T(gui_sweatbox_desk_remove_yes)));
    bn_wait(0.7);
    (void)text_snprintf(z, sizeof z, T(gui_edit_server_deleted), "EIZA");
    CHECK(strcmp(desk_last(), "rm airport EIZA") == 0 && desk_shelf(V2_SBX_F_AIRPORT, "EIZA", &n) == NULL && bn_says(z));
    CHECK(at_code("EIZA") != NULL); /* the session has its own copy */
    bn_close();
}

/* ---- a server that knows one airport in a session ------------------------------------------------------- */

static void older_server(void)
{
    bn_text x;
    int n;
    bn_open(1360, 800, 1.0f, "");
    desk_scene(6);
    desk_one = 1;
    bn_net(SBW_ONLINE, NULL);
    bn_frames(8);
    bn_wait(0.8);
    CHECK(!ctl_airports_known(tab()) && view()->nairports == 1 && is_at("EIZZ"));
    n = desk_sent();
    sbc_look(tab()->c, desk_at_no(1, 0, 0), 4.0); /* no "center": it would be refused */
    bn_wait(1.5);
    CHECK(desk_sent() == n);
    bn_chord('K', GK_MOD_CMD);
    bn_wait(0.5);
    CHECK(tab()->menu == MENU_PLACES && !bn_sees_like(bn_fill(T(gui_sweatbox_place_let_alone), "*")));
    shot("older-server");
    bn_hold(NK_KEY_SHIFT, 1);
    bn_type("eick");
    bn_key(NK_KEY_ENTER);
    bn_hold(NK_KEY_SHIFT, 0);
    bn_wait(1.0);
    CHECK(strcmp(desk_last(), "airport EICK") == 0); /* the same as without Shift: it has nothing else */
    bn_chord(GK_ESC, 0);
    bn_click_on(T(gui_sweatbox_control_add));
    bn_wait(0.5);
    CHECK(tab()->side == SIDE_ADD && !text_in(T(gui_sweatbox_add_airport), 1060.0f, 40.0f, 1360.0f, 700.0f, &x));
    press_panel(T(gui_sweatbox_add_add));
    CHECK(strncmp(desk_last(), "add ", 4) == 0 && strchr(desk_last(), '/') == NULL);
    bn_close();
}

void many_airports(const char *dir)
{
    shots = dir;
    first_minute();
    from_the_world();
    to_another();
    nobody_has_it();
    look_there();
    aircraft_everywhere();
    adding();
    on_the_ground();
    everything();
    editors();
    older_server();
    pictures();
    by_its_ring();
    bar_elsewhere();
}
