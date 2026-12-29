/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The frame of the Control tab: the row at the top, the panel over the map, the list in its groups, the messages, the
 * command field. With a directory it leaves pictures there, of 0, 2, 15 and 50 aircraft at three sizes:
 * SBXUI_ONLY=frame build/sbxui DIR */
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

static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

/* ---- what the frame does -------------------------------------------------------------------- */

static char conf[600];

/* A window with the session of the desk and n aircraft. */
static void scene(int w, int h, int n)
{
    bn_open(w, h, 1.0f, conf);
    bn_net(SBW_ONLINE, NULL);
    desk_scene(n);
    bn_frames(8);
    bn_wait(0.5);
}

static uint64_t id_of(const char *cs) { return desk_find(cs)->session; }

/* The nth text z whose left upper corner is in this part of the window. */
static int in_part(const char *z, float x0, float y0, float x1, float y1, bn_text *out)
{
    int i;
    for (i = 0; bn_find(z, 1, i, out); i++)
        if (out->r.x >= x0 && out->r.x < x1 && out->r.y >= y0 && out->r.y < y1)
            return 1;
    return 0;
}

static void click_text(const bn_text *x) { bn_click(x->r.x + 3.0f, x->r.y + x->r.h / 2.0f); }

/* The server says who waits, since when; the others do not. */
static void waits(const char *cs, int what, int since)
{
    v2_sbx_aircraft *a = desk_find(cs);
    a->waits = (uint8_t)what;
    a->waits_s = since;
}
static void nobody_waits(void)
{
    int i;
    for (i = 0; i < desk_nac; i++) {
        desk_ac[i].waits = V2_SBX_WAITS_NO;
        desk_ac[i].waits_s = -1;
    }
}

/* 1. One row above, one below, and the map has what is left. */
static void one_row(void)
{
    static const int size[][3] = {{1360, 800, 45}, {1024, 640, 38}, {900, 560, 30}};
    bn_text x, dot;
    const sbv_view *v;
    size_t i;
    int n;
    for (i = 0; i < 3; i++) {
        const float w = (float)size[i][0], h = (float)size[i][1];
        scene(size[i][0], size[i][1], 16);
        /* what one needs at any time is there, whole, at every size; nothing is in the row below the tabs any more */
        CHECK(in_part(T(gui_sweatbox_control_pause), 200.0f, 0.0f, w, 40.0f, &x) && in_part("0:30:34", 200.0f, 0.0f, w, 40.0f, &x));
        CHECK(in_part(bn_fill(T(gui_sweatbox_control_back), 30), 200.0f, 0.0f, w, 40.0f, &x));
        CHECK(in_part(T(gui_sweatbox_control_add), 200.0f, 0.0f, w, 40.0f, &x) && in_part(T(gui_sweatbox_control_session), 200.0f, 0.0f, w, 40.0f, &x));
        CHECK(in_part("EIZZ", 200.0f, 0.0f, w, 40.0f, &x));
        CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
        v = sbc_view(tab()->c);
        CHECK(v->y == 40.0f && v->x + v->w == w);
        /* the command field is the last thing in the window, one row */
        CHECK(in_part(T(gui_sweatbox_control_send), w - 100.0f, h - 40.0f, w, h, &x));
        ctl_select(tab(), id_of("EIN12A"), 1);
        bn_wait(0.6);
        CHECK(100.0f * v->w * v->h >= (float)size[i][2] * w * h);
        CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
        bn_close();
    }
    /* a name that is too long gives way to the buttons; the numbers went before */
    scene(900, 560, 16);
    gw_copy(desk_session[0].name, sizeof desk_session[0].name, "Ground and tower with a very long name");
    desk_tell();
    bn_wait(0.3);
    CHECK(!in_part(desk_session[0].name, 200.0f, 0.0f, 900.0f, 40.0f, &x) && in_part("EIZZ", 200.0f, 0.0f, 900.0f, 40.0f, &x));
    CHECK(in_part(T(gui_sweatbox_control_add), 200.0f, 0.0f, 900.0f, 40.0f, &x) && bn_cut_text() == 0 && bn_crossed() == 0);
    bn_close();

    /* back, with the button and by the menu beside it */
    scene(1360, 800, 16);
    CHECK(bn_click_on(bn_fill(T(gui_sweatbox_control_back), 30)) && strcmp(desk_last(), "back 30") == 0);
    CHECK(bn_find(bn_fill(T(gui_sweatbox_control_back), 30), 1, 0, &x));
    n = desk_sent();
    bn_click(x.r.x + x.r.w + 20.0f, x.r.y + 6.0f);
    CHECK(tab()->menu == MENU_BACK && desk_sent() == n);
    CHECK(bn_cut_text() == 0);
    bn_click_on(bn_fill(T(gui_sweatbox_menu_seconds), 15));
    CHECK(strcmp(desk_last(), "back 15") == 0 && tab()->menu == MENU_SHUT);
    bn_click(x.r.x + x.r.w + 20.0f, x.r.y + 6.0f);
    CHECK(bn_find(bn_fill(T(gui_sweatbox_menu_minutes), 5), 1, 0, &x)); /* the first is back, the second forward */
    click_text(&x);
    CHECK(strcmp(desk_last(), "back 300") == 0);
    CHECK(bn_find(bn_fill(T(gui_sweatbox_control_back), 30), 1, 0, &x));
    bn_click(x.r.x + x.r.w + 20.0f, x.r.y + 6.0f);
    CHECK(bn_find(bn_fill(T(gui_sweatbox_menu_minutes), 5), 1, 1, &x));
    click_text(&x);
    CHECK(strcmp(desk_last(), "skip 300") == 0);
    /* with the keys: down to the third, Enter */
    CHECK(bn_find(bn_fill(T(gui_sweatbox_control_back), 30), 1, 0, &x));
    bn_click(x.r.x + x.r.w + 20.0f, x.r.y + 6.0f);
    bn_move(700.0f, 400.0f);
    bn_key(NK_KEY_DOWN);
    bn_key(NK_KEY_DOWN);
    bn_key(NK_KEY_DOWN);
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "back 60") == 0 && tab()->menu == MENU_SHUT);
    /* a click beside the menu shuts it, and is for nothing else; Esc does, too */
    n = desk_sent();
    bn_click(x.r.x + x.r.w + 20.0f, x.r.y + 6.0f);
    CHECK(tab()->menu == MENU_BACK);
    bn_click_on(T(gui_sweatbox_control_pause));
    CHECK(tab()->menu == MENU_SHUT && desk_sent() == n);
    bn_click(x.r.x + x.r.w + 20.0f, x.r.y + 6.0f);
    bn_chord(GK_ESC, 0);
    CHECK(tab()->menu == MENU_SHUT && desk_sent() == n);
    /* with nothing to go back to there is still forward */
    desk_session[0].rewind_s = 0;
    desk_tell();
    bn_wait(0.6);
    bn_click(x.r.x + x.r.w + 20.0f, x.r.y + 6.0f);
    bn_click_on(bn_fill(T(gui_sweatbox_menu_seconds), 15));
    CHECK(desk_sent() == n && tab()->menu == MENU_BACK);
    CHECK(bn_find(bn_fill(T(gui_sweatbox_menu_minutes), 1), 1, 1, &x));
    click_text(&x);
    CHECK(strcmp(desk_last(), "skip 60") == 0);
    /* pause: the same place, whatever it says */
    CHECK(bn_find(T(gui_sweatbox_control_pause), 1, 0, &x));
    bn_click(x.r.x + 3.0f, x.r.y + 6.0f);
    CHECK(strcmp(desk_last(), "p") == 0);
    bn_wait(0.6);
    bn_click(x.r.x + 3.0f, x.r.y + 6.0f);
    CHECK(strcmp(desk_last(), "un") == 0);
    bn_wait(0.6);
    /* the network is a dot: its name when the mouse rests there */
    CHECK(sbw_net_name(bn_w)[0] != '\0' && !bn_sees(sbw_net_name(bn_w)));
    bn_move(1342.0f, 20.0f);
    bn_wait(0.8);
    CHECK(bn_find(sbw_net_name(bn_w), 1, 0, &dot) && dot.r.y < 100.0f);
    CHECK(bn_cut_text() == 0);
    bn_move(700.0f, 400.0f);
    /* what the window has to say is over the command field here; the other tabs have their line below */
    sbw_say(bn_w, SBW_NOTE, "Something was kept.");
    bn_wait(0.2);
    CHECK(in_part("Something was kept.", 300.0f, 800.0f - 40.0f - 34.0f, 1360.0f, 760.0f, &x));
    bn_click_on(T(gui_sweatbox_tab_airport));
    sbw_say(bn_w, SBW_NOTE, "Something was kept.");
    bn_wait(0.2);
    CHECK(in_part("Something was kept.", 0.0f, 800.0f - 30.0f, 1360.0f, 800.0f, &x));
    CHECK(!bn_sees(T(gui_sweatbox_control_send)) && bn_cut_text() == 0 && bn_crossed() == 0);
    bn_click_on(T(gui_sweatbox_tab_control));
    bn_wait(0.2);
    CHECK(bn_sees(T(gui_sweatbox_control_send)));
    /* F1 and its entry in the menu are the same */
    bn_click_on(T(gui_sweatbox_control_session));
    bn_click_on(T(gui_sweatbox_menu_help));
    bn_wait(0.2);
    CHECK(bn_sees(T(gui_sweatbox_help_help)));
    bn_close();
}

static void on_screen(sbx_pt at, double *x, double *y) { sbv_screen(sbc_view(tab()->c), sbc_xy(tab()->c, at), x, y); }

/* 2. The panel lies over the map: the picture stays where it is when it comes and goes. */
static void over_the_map(void)
{
    int fitted;
    const sbv_view *v;
    double x0, y0, x1, y1, ppf, was, most = 0.0;
    bn_text x;
    uint64_t id;
    int i;
    for (fitted = 0; fitted < 2; fitted++) {
        scene(1360, 800, 16);
        v = sbc_view(tab()->c);
        if (fitted)
            sbc_fit_airport(tab()->c);
        else
            sbc_look(tab()->c, desk_at(-2000, 1000), 3.0);
        bn_wait(0.6);
        CHECK(v->w == 1060.0f && !bn_sees(bn_ask(T(gui_sweatbox_aircraft_more))));
        CHECK(in_part(T(gui_sweatbox_map_fit_airport), 1100.0f, 40.0f, 1360.0f, 100.0f, &x));
        on_screen(desk_at(0, 0), &x0, &y0);
        ppf = v->ppf;
        ctl_select(tab(), id_of("AFR61JK"), 1); /* well to the left */
        bn_wait(1.0);
        on_screen(desk_at(0, 0), &x1, &y1);
        CHECK(v->x == 300.0f && v->w == 760.0f && bn_sees(bn_ask(T(gui_sweatbox_aircraft_more))));
        CHECK(fabs(x1 - x0) < 0.01 && fabs(y1 - y0) < 0.01 && v->ppf == ppf);
        /* its buttons and what is said on it are where it is seen */
        CHECK(in_part(T(gui_sweatbox_map_fit_airport), 800.0f, 40.0f, 1060.0f, 100.0f, &x) && x.r.x + x.r.w < 1060.0f);
        CHECK(bn_cut_text() == 0);
        bn_chord(GK_ESC, 0);
        bn_wait(1.0);
        on_screen(desk_at(0, 0), &x1, &y1);
        CHECK(tab()->sel == 0 && v->w == 1060.0f && fabs(x1 - x0) < 0.01 && fabs(y1 - y0) < 0.01 && v->ppf == ppf);
        bn_click_on(T(gui_sweatbox_control_add));
        bn_wait(1.0);
        on_screen(desk_at(0, 0), &x1, &y1);
        CHECK(v->w == 760.0f && fabs(x1 - x0) < 0.01 && fabs(y1 - y0) < 0.01);
        bn_chord(GK_ESC, 0);
        bn_wait(0.5);
        CHECK(v->w == 1060.0f);
        bn_close();
    }
    /* what would be under it comes into view: soon, but not at one stroke */
    scene(1360, 800, 16);
    v = sbc_view(tab()->c);
    sbc_look(tab()->c, desk_at(-4000, 1000), 3.0);
    bn_wait(0.6);
    id = id_of("EIN12A");
    on_screen(desk_at(4990, 2240), &x0, &y0);
    sbc_look(tab()->c, desk_at(-4000 - (1230.0 - x0) / v->ppf, 1000), 3.0);
    bn_wait(0.6);
    on_screen(desk_at(4990, 2240), &x0, &y0);
    CHECK(x0 > 1100.0 && x0 < 1350.0 && y0 > 60.0 && y0 < 660.0);
    ctl_select(tab(), id, 1);
    for (i = 0, was = x0; i < 60; i++) {
        bn_frames(1);
        on_screen(desk_at(4990, 2240), &x1, &y1);
        CHECK(x1 <= was + 0.5);
        most = fmax(most, was - x1);
        was = x1;
    }
    CHECK(x1 < 1050.0 && x1 > 300.0 && most < (x0 - x1) * 0.25);
    /* one that is seen beside it stays */
    on_screen(desk_at(0, 0), &x0, &y0);
    ctl_select(tab(), id_of("RYR4CX"), 1);
    bn_wait(1.0);
    on_screen(desk_at(0, 0), &x1, &y1);
    CHECK(fabs(x1 - x0) < 0.01 && fabs(y1 - y0) < 0.01);
    /* the mouse on the panel is not on the map: no wheel, no click, no drag */
    ctl_select(tab(), id_of("SAS1Q"), 1);
    bn_wait(0.6);
    sbc_fit_airport(tab()->c);
    bn_wait(0.6);
    bn_type("taxi ");
    ppf = v->ppf;
    bn_move(1200.0f, 560.0f);
    bn_wheel(3.0f);
    bn_click(1200.0f, 560.0f);
    bn_drag(1200.0f, 560.0f, 1240.0f, 500.0f);
    bn_wait(0.3);
    on_screen(desk_at(0, 0), &x1, &y1);
    CHECK(v->ppf == ppf && strcmp(tab()->line, "taxi ") == 0 && tab()->sel == id_of("SAS1Q"));
    bn_click(700.0f, 300.0f);
    CHECK(strcmp(tab()->line, "taxi ") != 0); /* on the map it is */
    bn_close();
}

/* The rows of the list as they are drawn: the nth callsign from the top. */
static int row_y(const char *cs, float *y)
{
    bn_text x;
    if (!in_part(cs, 0.0f, 76.0f, 100.0f, 860.0f, &x))
        return 0;
    *y = x.r.y;
    return 1;
}

static int number_of(const char *heading)
{
    bn_text h, z;
    int i;
    if (!bn_find(heading, 1, 0, &h))
        return -1;
    for (i = 0; bn_find("", 0, i, &z); i++)
        if (fabsf(z.r.y - h.r.y) < 1.0f && z.r.x > h.r.x && z.r.x < h.r.x + h.r.w + 12.0f)
            return atoi(z.text);
    return -1;
}

/* 3. The list: who waits is on top, the longest first, with one button; nothing moves under the mouse. */
static void by_situation(void)
{
    float ein = 0, eip = 0, sas = 0, ryr = 0, was = 0, y = 0;
    bn_text x, button;
    int n;
    char z[80];
    scene(1360, 900, 16);
    nobody_waits();
    waits("EIN12A", V2_SBX_WAITS_YOU, 1834 - 65);
    waits("EIN45P", V2_SBX_WAITS_YOU, 1834 - 200);
    waits("EIN9KR", V2_SBX_WAITS_BEHIND, 1800);
    waits("SAS1Q", V2_SBX_WAITS_HELD, 1700);
    desk_tell();
    bn_wait(0.6);
    CHECK(number_of(T(gui_sweatbox_list_waiting)) == 2 && number_of(T(gui_sweatbox_list_moving)) == 13 && number_of(T(gui_sweatbox_list_parked)) == 1);
    CHECK(row_y("EIN45P", &eip) && row_y("EIN12A", &ein) && row_y("SAS1Q", &sas) && row_y("RYR4CX", &ryr) && row_y("BAW837", &y));
    CHECK(eip < ein && ein < ryr && ryr < sas && sas < y);
    CHECK(bn_sees("3:20") && bn_sees("1:05")); /* how long */
    CHECK(in_part(T(gui_sweatbox_list_held), 0.0f, sas, 200.0f, sas + 30.0f, &x)); /* told to: it is not forgotten, and not waiting */
    /* one click for the first thing to do, without selecting it */
    CHECK(in_part(bn_fill(T(gui_sweatbox_action_take_off), "28R"), 0.0f, ein, 300.0f, ein + 70.0f, &x));
    bn_wait(0.5);
    button = x;
    click_text(&x);
    CHECK(strcmp(desk_last(), "EIN12A: cto") == 0 && tab()->sel == 0);
    bn_move(700.0f, 300.0f);
    bn_wait(0.5);
    /* while a line asks for another aircraft its row has no button: a click there means that aircraft */
    n = desk_sent();
    ctl_select(tab(), desk_find("SAS1Q")->session, 0);
    ctl_write(tab(), "giveway ");
    bn_wait(0.5);
    CHECK(ctl_naming(tab()) && row_y("EIN12A", &was) && was == ein);
    CHECK(!in_part(bn_fill(T(gui_sweatbox_action_take_off), "28R"), 0.0f, ein, 300.0f, ein + 70.0f, &x));
    click_text(&button);
    bn_wait(0.5);
    CHECK(strcmp(tab()->line, "giveway ein12a") == 0 && desk_sent() == n && strcmp(tab()->sel_cs, "SAS1Q") == 0);
    ctl_write(tab(), "");
    ctl_select(tab(), 0, 0);
    bn_move(700.0f, 300.0f);
    bn_wait(0.5);
    CHECK(in_part(bn_fill(T(gui_sweatbox_action_take_off), "28R"), 0.0f, ein, 300.0f, ein + 70.0f, &x));
    /* F2: by how long they wait, round and round; and into view */
    sbc_look(tab()->c, desk_at(-60000, 30000), 3.0);
    bn_wait(0.3);
    bn_chord(GK_F1 + 1, 0);
    CHECK(strcmp(tab()->sel_cs, "EIN45P") == 0);
    bn_wait(1.0);
    {
        const sbv_view *v = sbc_view(tab()->c);
        double mx, my;
        on_screen(desk_at(4900, 2600), &mx, &my);
        CHECK(mx > (double)v->x && mx < (double)(v->x + v->w) && my > (double)v->y && my < (double)(v->y + v->h));
    }
    bn_chord(GK_F1 + 1, 0);
    CHECK(strcmp(tab()->sel_cs, "EIN12A") == 0);
    bn_chord(GK_F1 + 1, 0);
    CHECK(strcmp(tab()->sel_cs, "EIN45P") == 0);
    bn_chord(GK_ESC, 0);
    /* the mouse is on the list: one begins to wait, one goes on, and no row moves; the number says it */
    CHECK(row_y("RYR4CX", &ryr) && row_y("EIN45P", &eip) && row_y("SAS1Q", &sas));
    bn_move(60.0f, sas + 5.0f);
    bn_wait(0.3);
    waits("RYR4CX", V2_SBX_WAITS_YOU, 1000);
    waits("EIN45P", V2_SBX_WAITS_NO, -1);
    desk_tell();
    bn_wait(0.6);
    CHECK(row_y("RYR4CX", &was) && was == ryr && row_y("EIN45P", &was) && was == eip && row_y("SAS1Q", &was) && was == sas);
    CHECK(number_of(T(gui_sweatbox_list_waiting)) == 2 && number_of(T(gui_sweatbox_list_moving)) == 13);
    waits("SAS1Q", V2_SBX_WAITS_YOU, 900);
    desk_tell();
    bn_wait(0.6);
    CHECK(number_of(T(gui_sweatbox_list_waiting)) == 3 && row_y("SAS1Q", &was) && was == sas);
    bn_move(700.0f, 300.0f);
    bn_wait(0.3);
    CHECK(row_y("SAS1Q", &sas) && row_y("RYR4CX", &ryr) && row_y("EIN12A", &ein) && row_y("EIN45P", &eip) && sas < ryr && ryr < ein && ein < eip);
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    /* another order, by the menu; it is kept */
    CHECK(bn_find(T(gui_sweatbox_list_search), 1, 0, &x));
    bn_click(278.0f, x.r.y + 6.0f);
    CHECK(tab()->menu == MENU_SORT);
    bn_click_on(T(gui_sweatbox_menu_by_altitude));
    bn_move(700.0f, 300.0f);
    bn_wait(0.3);
    CHECK(number_of(T(gui_sweatbox_list_waiting)) == -1);
    CHECK(row_y("UAE161", &y) && row_y("DLH4WN", &was) && y < was && y < 120.0f); /* the highest first */
    CHECK(strcmp(sbw_conf(bn_w, "control.sort"), "2") == 0 && SCT_BY_ALT == 2);
    bn_close();

    /* many that are parked are folded away; a click on their heading, or on one of them on the map, opens them */
    scene(1360, 800, 16);
    nobody_waits();
    for (n = 2; n < 12; n++)
        desk_ac[n].st = SBX_ST_PARKED;
    desk_tell();
    bn_wait(0.6);
    n = number_of(T(gui_sweatbox_list_parked));
    CHECK(n == 10 && tab()->folded);
    snprintf(z, sizeof z, "%s", desk_ac[2].callsign);
    CHECK(tab()->list.row[tab()->list.n - 1u].group == SCT_PARKED);
    CHECK(desk_ac[2].st == SBX_ST_PARKED);
    ctl_select(tab(), desk_ac[2].session, 1);
    bn_wait(0.5);
    CHECK(!tab()->folded && row_y(z, &y));
    CHECK(bn_click_on(T(gui_sweatbox_list_parked)));
    bn_wait(0.3);
    CHECK(tab()->folded && number_of(T(gui_sweatbox_list_parked)) == n);
    CHECK(bn_click_on(T(gui_sweatbox_list_parked)));
    bn_wait(0.3);
    CHECK(!tab()->folded);
    bn_close();
    /* few are not */
    scene(1360, 800, 16);
    CHECK(!tab()->folded && number_of(T(gui_sweatbox_list_parked)) != 0);
    bn_close();
}

/* 5. Three lines with what aircraft say; opened, everything. */
static void messages(void)
{
    bn_text x;
    char file[600];
    int i;
    snprintf(file, sizeof file, "%s/frame.conf", getenv("HOME"));
    (void)remove(file);
    snprintf(conf, sizeof conf, "%s", file);
    scene(1360, 800, 16);
    CHECK(tab()->log_h == STRIP_H && bn_sees(T(gui_sweatbox_conversation_no_reports)) && !bn_sees(T(gui_sweatbox_conversation_reports)));
    for (i = 0; i < 4; i++) {
        char z[40];
        snprintf(z, sizeof z, "Established, number %d.", i);
        desk_say(V2_SBX_R_REPORT, id_of("DLH4WN"), z);
    }
    ctl_say(tab(), id_of("EIXYZ"), "id");
    desk_refuse("sq", "That is no squawk.");
    ctl_say(tab(), id_of("EIXYZ"), "sq 9999");
    bn_wait(0.4);
    ctl_forgive(tab(), id_of("EIXYZ"));
    bn_wait(0.2);
    /* the last three reports; what was sent, its answers and refusals are not among them */
    CHECK(!bn_sees("Established, number 0.") && in_part("Established, number 1.", 300.0f, 698.0f, 800.0f, 760.0f, &x) && bn_sees("Established, number 3."));
    CHECK(bn_count("id") == 0 && bn_count("sq 9999") == 0 && bn_count("That is no squawk.") == 0);
    /* a click on one is a click on the aircraft */
    click_text(&x);
    CHECK(strcmp(tab()->sel_cs, "DLH4WN") == 0);
    bn_chord(GK_ESC, 0);
    bn_wait(0.5);
    bn_click(1342.0f, 713.0f); /* the arrow at the right */
    bn_wait(0.2);
    CHECK(tab()->log_h > STRIP_H && bn_sees(T(gui_sweatbox_conversation_reports)));
    CHECK(bn_sees("Established, number 0.") && bn_count("id") == 1 && bn_count("sq 9999") == 1 && bn_count("That is no squawk.") == 1);
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    bn_click_on(T(gui_sweatbox_conversation_errors));
    bn_wait(0.2);
    CHECK(!bn_sees("Established, number 0.") && bn_count("That is no squawk.") == 1);
    bn_close();
    /* the next time it is open again, and as large as it was */
    scene(1360, 800, 16);
    CHECK(tab()->log_h > STRIP_H && bn_sees(T(gui_sweatbox_conversation_reports)));
    CHECK(bn_find(T(gui_sweatbox_conversation_reports), 1, 0, &x));
    bn_click(1342.0f, x.r.y + 6.0f);
    bn_wait(0.2);
    CHECK(tab()->log_h == STRIP_H && !bn_sees(T(gui_sweatbox_conversation_reports)));
    bn_close();
    (void)remove(file);
    conf[0] = '\0';
}

/* 6. A refusal is said once, and what was refused is there to be corrected. */
static void refusals(void)
{
    static const char WHY[] = "There is no taxiway ZZ at this airport.";
    bn_text x;
    float y;
    int n, i, over;
    scene(1360, 800, 16);
    bn_click_on("SAS1Q");
    bn_wait(0.5);
    desk_refuse("taxi", WHY);
    bn_type("taxi zz 28r");
    bn_key(NK_KEY_ENTER);
    bn_wait(0.4);
    for (i = over = n = 0; bn_find(WHY, 1, i, &x); i++) { /* the panel's head is somebody else's to change */
        over += x.r.y > 710.0f && x.r.y < 760.0f && x.r.x > 300.0f;
        n += x.r.x < 1060.0f;
    }
    CHECK(over == 1 && n == 1);
    CHECK(strcmp(tab()->line, "taxi zz 28r") == 0 && sbw_focused(bn_w) == EDIT_CMD);
    CHECK(ctl_error_of(tab(), id_of("SAS1Q")) != NULL); /* the red mark in its row */
    n = desk_sent();
    bn_type("taxi k 28r"); /* all of it was marked: a new line takes its place */
    CHECK(strcmp(tab()->line, "taxi k 28r") == 0);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.4);
    CHECK(desk_sent() == n + 1 && strcmp(desk_last(), "SAS1Q: taxi k 28r") == 0);
    CHECK(ctl_error_of(tab(), id_of("SAS1Q")) == NULL && !tab()->toast_on && !bn_sees(WHY));
    /* refused from a button of the list, for another one than the one selected, while something is being written */
    bn_type("say hold");
    desk_refuse("cto", WHY);
    CHECK(row_y("EIN12A", &y) && in_part(bn_fill(T(gui_sweatbox_action_take_off), "28R"), 0.0f, y, 300.0f, y + 70.0f, &x));
    click_text(&x);
    bn_wait(0.4);
    CHECK(strcmp(desk_last(), "EIN12A: cto") == 0);
    CHECK(strcmp(tab()->line, "say hold") == 0 && strcmp(tab()->sel_cs, "SAS1Q") == 0);
    CHECK(in_part("EIN12A", 300.0f, 700.0f, 1060.0f, 760.0f, &x) && bn_count(WHY) == 1); /* it says whose it is */
    CHECK(bn_cut_text() == 0);
    /* "Edit again" goes there; what was written is put away, not lost */
    bn_click_on(T(gui_sweatbox_control_edit_again));
    bn_wait(0.5);
    CHECK(strcmp(tab()->sel_cs, "EIN12A") == 0 && strcmp(tab()->line, "cto") == 0);
    CHECK(!bn_sees(T(gui_sweatbox_control_edit_again)));
    bn_click_on("SAS1Q");
    CHECK(strcmp(tab()->line, "say hold") == 0);
    /* Esc takes it away before it takes the line */
    bn_wait(0.5);
    desk_refuse("sq", WHY);
    ctl_say(tab(), id_of("EIXYZ"), "sq 1");
    bn_wait(0.4);
    CHECK(tab()->toast_on);
    bn_chord(GK_ESC, 0);
    CHECK(!tab()->toast_on && strcmp(tab()->line, "say hold") == 0);
    bn_close();
}

/* 7. What is begun for one is sent to that one, or to nobody. */
static void lines(void)
{
    static const char *const cs[] = {"EIN12A", "SAS1Q", "RYR4CX", "EIXYZ", "DLH4WN"};
    char want[60], begun[5][60];
    uint32_t r = 20261229u;
    int i, sent = 0, n;
    scene(1360, 800, 16);
    ctl_select(tab(), id_of("EIN12A"), 1);
    bn_wait(0.5);
    bn_type("say one");
    ctl_select(tab(), id_of("SAS1Q"), 1);
    bn_wait(0.5);
    CHECK(tab()->line[0] == '\0');
    bn_key(NK_KEY_ENTER);
    CHECK(desk_sent() == 0);
    bn_type("say two");
    bn_hold(NK_KEY_CTRL, 1); /* any other way to another one is the same */
    bn_key(NK_KEY_DOWN);
    bn_hold(NK_KEY_CTRL, 0);
    CHECK(tab()->sel != id_of("SAS1Q") && tab()->line[0] == '\0');
    ctl_select(tab(), id_of("EIN12A"), 1);
    CHECK(strcmp(tab()->line, "say one") == 0);
    ctl_select(tab(), 0, 0);
    CHECK(tab()->line[0] == '\0');
    ctl_select(tab(), id_of("SAS1Q"), 1);
    CHECK(strcmp(tab()->line, "say two") == 0);
    bn_wait(0.5);
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "SAS1Q: say two") == 0);
    /* Up has what was sent, for whomever: that is another thing, and asked for */
    ctl_select(tab(), id_of("RYR4CX"), 1);
    bn_wait(0.5);
    bn_key(NK_KEY_UP);
    CHECK(strcmp(tab()->line, "say two") == 0);
    bn_chord(GK_ESC, 0);
    bn_chord(GK_ESC, 0);
    /* sent, it is not begun any more */
    ctl_select(tab(), id_of("SAS1Q"), 1);
    CHECK(tab()->line[0] == '\0');
    /* now in any order: every line says whom it was written for */
    memset(begun, 0, sizeof begun);
    ctl_select(tab(), id_of("EIN12A"), 1);
    ctl_write(tab(), "");
    for (i = 0, n = 0; i < 400; i++) {
        r = r * 1664525u + 1013904223u;
        switch (r >> 29) {
        case 0:
        case 1:
        case 2:
            n = (int)((r >> 16) % 5u);
            ctl_select(tab(), id_of(cs[n]), 0);
            bn_frames(2);
            break;
        case 3:
        case 4:
        case 5:
            if (begun[n][0] == '\0') {
                snprintf(begun[n], sizeof begun[n], "say %s %d", cs[n], i);
                bn_type(begun[n]);
            }
            break;
        case 6:
            bn_key(NK_KEY_ENTER);
            if (begun[n][0] != '\0') {
                snprintf(want, sizeof want, "%s: %s", cs[n], begun[n]);
                CHECK(strcmp(desk_last(), want) == 0);
                begun[n][0] = '\0';
                sent++;
            }
            break;
        default:
            bn_wait(0.4);
            break;
        }
        CHECK(strcmp(tab()->line, begun[n]) == 0);
    }
    CHECK(sent > 20);
    CHECK(desk_sent() == sent + 1);
    /* it is gone while something is written for it: nobody else gets that, and Up still has it */
    ctl_select(tab(), id_of("EIXYZ"), 1);
    ctl_write(tab(), "say gone");
    desk_forget(id_of("EIXYZ"));
    bn_wait(2.0);
    CHECK(tab()->sel == 0 && tab()->line[0] == '\0');
    bn_wait(0.5);
    bn_key(NK_KEY_UP);
    CHECK(strcmp(tab()->line, "say gone") == 0);
    bn_close();
}

/* ---- pictures ---------------------------------------------------------------------------- */

static sbx_apt eidw;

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

static void hear(void *ctx, const char *line) { gw_copy(ctx, 400, line); }

/* A command given to the simulation, not by the window. */
static void sim(const char *cs, const char *line)
{
    char last[400] = "";
    const v2_sbx_aircraft *a = cs != NULL ? desk_find(cs) : NULL;
    if ((cs != NULL && a == NULL) || sbx_sim_command(desk_sim(), a != NULL ? (uint32_t)(a->session - 1000u) : 0, line, hear, last) != 0)
        printf("sim %s: %s: %s\n", cs != NULL ? cs : "", line, last);
    bn_wait(1.1);
}

static void skip(int s)
{
    char z[40];
    snprintf(z, sizeof z, "skip %d", s);
    sim(NULL, z);
    sbx_sim_set_paused(desk_sim(), 0);
}

static void dublin(const char *name)
{
    char err[200] = "";
    v2_sbx_session *s;
    bn_open(1360, 800, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(0);
    bn_frames(8);
    desk_fly(1.0);
    CHECK(sbx_sim_set_airport(desk_sim(), &eidw, err, sizeof err) == 0);
    s = &desk_session[0];
    gw_copy(s->icao, sizeof s->icao, eidw.icao);
    gw_copy(s->airport, sizeof s->airport, eidw.icao);
    gw_copy(s->name, sizeof s->name, name);
    desk_airport(&eidw);
    bn_wait(1.0);
    sbc_fit_airport(tab()->c);
    bn_wait(0.5);
}

static void pick(const char *cs)
{
    const v2_sbx_aircraft *a = sbxc_by_callsign(sbw_box(bn_w), cs);
    if (a != NULL)
        ctl_select(tab(), a->session, 1);
    else
        printf("pick: no %s\n", cs);
    bn_wait(0.6);
}

static void picture(const char *dir, const char *name)
{
    static const int SIZE[][2] = {{1360, 800}, {1024, 640}, {900, 560}};
    float keep = tab()->list_w;
    int i;
    for (i = 0; i < 3; i++) {
        char z[600];
        const sbv_view *v;
        bn_resize(SIZE[i][0], SIZE[i][1]);
        sbc_fit_airport(tab()->c);
        bn_wait(0.6);
        v = sbc_view(tab()->c);
        printf("%s %dx%d: map %.0f x %.0f, %.1f %%\n", name, SIZE[i][0], SIZE[i][1], (double)v->w, (double)v->h,
               100.0 * (double)(v->w * v->h) / (double)(SIZE[i][0] * SIZE[i][1]));
        snprintf(z, sizeof z, "%s/%s-%d.png", dir, name, SIZE[i][0]);
        (void)bn_shot(z);
    }
    bn_resize(1360, 800);
    tab()->list_w = keep;
    bn_frames(6);
}

static void pictures(const char *dir)
{
    buf b;
    int i;
    whole_file(FILES "EIDW.airport.json", &b);
    CHECK(sbx_airport_read(slice_make(b.p, b.len), &eidw, NULL, NULL) == 0);
    buf_free(&b);

    dublin("Evening");
    bn_move(285.0f, 1.0f);
    picture(dir, "00-aircraft");
    sim(NULL, "add i l j @401r a320");
    sim(NULL, "add i l j 28r 6 a320");
    picture(dir, "02-aircraft");
    bn_close();

    dublin("Evening");
    sim(NULL, "departures 6");
    sim(NULL, "arrivals 28r 5 5");
    for (i = 0; i < 2; i++) {
        char z[60];
        snprintf(z, sizeof z, "add v s p -%d %d 1500 c172", 150 + i * 32, 5 + i);
        sim(NULL, z);
    }
    sim(desk_ac[0].callsign, "push");
    sim(desk_ac[1].callsign, "taxi 28l");
    sim(desk_ac[2].callsign, "push");
    skip(150);
    sim(desk_ac[3].callsign, "taxi 28l");
    skip(140);
    bn_wait(2.0);
    ctl_select(tab(), 0, 0);
    bn_move(285.0f, 1.0f);
    picture(dir, "15-aircraft");
    pick(desk_ac[1].callsign);
    picture(dir, "15-selected");
    bn_type("taxi zz 28l");
    desk_refuse("taxi", "There is no taxiway ZZ at this airport.");
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    picture(dir, "15-refused");
    bn_close();

    dublin("Evening");
    sim(NULL, "departures 28");
    sim(NULL, "arrivals 28r 10 4");
    sim(NULL, "arrivals 28l 6 5");
    for (i = 0; i < 6; i++) {
        char z[60];
        snprintf(z, sizeof z, "add v s p -%d %d 1500 c172", 150 + i * 12, 5 + i);
        sim(NULL, z);
    }
    for (i = 0; i < 9; i++)
        if (desk_ac[i].st == SBX_ST_PARKED)
            sim(desk_ac[i].callsign, i % 3 ? "taxi 28l" : "push");
    skip(120);
    bn_wait(2.0);
    printf("%d aircraft\n", desk_nac);
    ctl_select(tab(), 0, 0);
    bn_move(285.0f, 1.0f);
    picture(dir, "50-aircraft");
    pick(desk_ac[4].callsign);
    picture(dir, "50-selected");
    bn_type("cto");
    picture(dir, "50-typing");
    bn_chord(GK_ESC, 0);
    bn_chord(GK_ESC, 0);
    desk_refuse("taxi", "There is no taxiway ZZ at this airport.");
    ctl_say(tab(), desk_ac[2].session, "taxi zz 28l");
    bn_wait(0.3);
    picture(dir, "50-refused-another");
    ctl_select(tab(), 0, 0);
    ctl_say(tab(), 0, "p");
    tab()->log_h = tab()->log_full;
    bn_wait(0.3);
    picture(dir, "50-messages");
    tab()->log_h = STRIP_H;
    ctl_drop_open(tab(), MENU_SESSION, nk_rect(784, 6, 78, 28));
    picture(dir, "50-menu");
    tab()->menu = MENU_SHUT;
    bn_chord(GK_INSERT, 0);
    bn_wait(0.5);
    picture(dir, "50-adding");
    bn_close();
    sbx_apt_free(&eidw);
}

void control_frame(const char *dir)
{
    one_row();
    over_the_map();
    by_situation();
    messages();
    refusals();
    lines();
    if (dir != NULL)
        pictures(dir);
}
