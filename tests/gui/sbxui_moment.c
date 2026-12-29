/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The wrong moment, in the Control tab: something changes while a menu is open, a line is written or a key goes down, an aircraft is
 * deleted, renamed or told by somebody else, the session goes back in time or is another one. Nothing may be said to the wrong
 * aircraft, and nothing that was not meant. SBXUI_ONLY=moment build/sbxui */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "bench.h"
#include "desk.h"
#include "gui/input.h"
#include "gui/ui_sbxact.h"
#include "gui/ui_sbxnav.h"
#include "sbxui.h"
#include "sweatbox/native.h"
#include "text/gui.h"

static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

static void scene(int w, int h, int n)
{
    bn_open(w, h, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(n);
    bn_frames(8);
    bn_wait(0.5);
}

static void pick(const char *cs)
{
    ctl_select(tab(), desk_find(cs)->session, 1);
    bn_wait(0.6);
}

/* An aircraft of the desk is as it says, for the window to see. */
static void tell(void)
{
    desk_tell();
    bn_frames(4);
}

static int menu_open(void) { return tab()->act->menu != 0; }

/* 1. The keyboard is the command line's also after a click beside it: "Enter sends it" is on the screen. */
static void enter_after_a_click(void)
{
    int n;
    scene(1360, 800, 15);
    pick("EIN12A");
    bn_type("fh 250");
    n = desk_sent();
    bn_click(700.0f, 200.0f); /* the map */
    bn_frames(2);
    if (strcmp(tab()->line, "fh 250") != 0) { /* there is an aircraft there: not what this is about */
        CHECK(0);
        bn_close();
        return;
    }
    CHECK(desk_sent() == n);
    bn_key(NK_KEY_ENTER);
    bn_frames(3);
    CHECK(desk_sent() == n + 1 && strcmp(desk_last(), "EIN12A: fh 250") == 0);
    CHECK(tab()->line[0] == '\0');
    bn_key(NK_KEY_ENTER); /* nothing is written: nothing is sent */
    bn_frames(3);
    CHECK(desk_sent() == n + 1);
    bn_close();
}

/* 2. The menu with every instruction. */
static void menu_and_time(void)
{
    v2_sbx_aircraft *a;
    const sbx_cmd *c;
    bn_text tip;
    char z[24];
    int n;
    scene(1360, 800, 15);
    /* what is typed chooses what is called so, not what has the words somewhere */
    pick("EIDEF"); /* on final */
    bn_click_on(bn_ask(T(gui_sweatbox_aircraft_more)));
    CHECK(menu_open());
    bn_type("left ci"); /* "Circle left" is above it */
    bn_key(NK_KEY_ENTER);
    bn_frames(2);
    CHECK(!menu_open() && strcmp(desk_last(), "EIDEF: mlt") == 0);
    bn_click_on(bn_ask(T(gui_sweatbox_aircraft_more)));
    bn_type("orbit l"); /* a command is that command */
    bn_key(NK_KEY_ENTER);
    bn_frames(2);
    CHECK(!menu_open() && strcmp(desk_last(), "EIDEF: orbit l") == 0);

    /* the one that was chosen stays the one, when others come or go above it */
    pick("EIN12A");
    a = desk_find("EIN12A");
    bn_click_on(bn_ask(T(gui_sweatbox_aircraft_more)));
    bn_key(NK_KEY_DOWN);
    bn_key(NK_KEY_DOWN);
    bn_key(NK_KEY_DOWN);
    n = desk_sent();
    /* it goes: Enter that was on its way is for nothing, and says so */
    a->st = SBX_ST_FINAL;
    a->on_ground = 0;
    a->alt_ft = 1500;
    a->gs_kt = 140;
    gw_copy(a->runway, sizeof a->runway, "28R");
    gw_copy(a->status, sizeof a->status, "Final 28R");
    tell();
    CHECK(menu_open());
    bn_key(NK_KEY_ENTER);
    bn_frames(2);
    CHECK(desk_sent() == n && tab()->line[0] == '\0');
    CHECK(bn_says(bn_fill(T(gui_sweatbox_aircraft_changed), "%s", "%s")));
    bn_chord(GK_ESC, 0);
    CHECK(!menu_open());

    /* a click on a row that has only just come there */
    pick("EIDEF");
    a = desk_find("EIDEF");
    bn_click_on(bn_ask(T(gui_sweatbox_aircraft_more)));
    CHECK(menu_open());
    bn_move(tab()->act->menu_box.x + 60.0f, tab()->act->menu_box.y + 100.0f);
    bn_wait(0.6);
    n = desk_sent();
    a->st = SBX_ST_CLEAR;
    a->on_ground = 1;
    a->alt_ft = 240;
    a->gs_kt = 0;
    gw_copy(a->status, sizeof a->status, "Clear of the runway");
    tell();
    CHECK(menu_open());
    bn_press(0, 1);
    bn_press(0, 0);
    bn_frames(2);
    CHECK(desk_sent() == n && tab()->line[0] == '\0');
    bn_chord(GK_ESC, 0);
    bn_wait(0.5);

    /* what the row's command is, is said beside the menu, not over it */
    pick("EIN12A");
    bn_click_on(bn_ask(T(gui_sweatbox_aircraft_more)));
    bn_move(tab()->act->menu_box.x + 60.0f, tab()->act->menu_box.y + 100.0f);
    bn_wait(1.5);
    c = sbx_cmd_find(tab()->tip_next, strcspn(tab()->tip_next, " "));
    CHECK(menu_open() && c != NULL);
    if (c != NULL) {
        gw_copy(z, sizeof z, sbx_cmd_what(c, text_lang_now)); /* how it begins */
        CHECK(bn_find(z, 0, 0, &tip) && tip.r.x + tip.r.w < tab()->act->menu_box.x && tip.r.x > tab()->act->menu_box.x - 340.0f);
    }

    bn_type(T(gui_sweatbox_action_taxi));
    bn_move(tab()->act->menu_box.x + 60.0f, tab()->act->menu_box.y + 71.0f);
    bn_wait(0.5);
    bn_wait(1.0);
    CHECK(strcmp(tab()->tip_next, "taxi ") == 0 && bn_find("taxi: ", 0, 0, NULL)); /* not "taxi : ..." */

    /* the next one on the list by the keys: the menu was for the one before */
    bn_hold(NK_KEY_CTRL, 1);
    bn_key(NK_KEY_DOWN);
    bn_hold(NK_KEY_CTRL, 0);
    bn_frames(2);
    CHECK(tab()->sel != desk_find("EIN12A")->session && !menu_open());

    /* it is deleted while its menu is open */
    pick("EIN12A");
    bn_click_on(bn_ask(T(gui_sweatbox_aircraft_more)));
    CHECK(menu_open());
    n = desk_sent();
    desk_forget(desk_find("EIN12A")->session);
    bn_frames(3);
    CHECK(!menu_open());
    bn_key(NK_KEY_ENTER);
    bn_wait(6.0);
    CHECK(desk_sent() == n && tab()->sel == 0);
    bn_close();
}

static void click_in_panel(const char *z)
{
    bn_text x;
    int i;
    for (i = 0; bn_find(z, 1, i, &x) && x.r.x < tab()->side_at.x; i++) {}
    CHECK(x.r.x >= tab()->side_at.x);
    bn_click(x.r.x + 4.0f, x.r.y + 6.0f);
}

/* A press where the mouse is, so long after. What it sent, "" nothing. */
static const char *press_after(double s)
{
    int n = desk_sent();
    bn_wait(s);
    bn_press(0, 1);
    bn_press(0, 0);
    bn_frames(3);
    return desk_sent() == n ? "" : desk_sent() == n + 1 ? desk_last() : "more than one";
}

/* That text in the list, or in the panel. */
static int written(const char *z, int in_panel, bn_text *x)
{
    int i;
    for (i = 0; bn_find(z, 1, i, x); i++)
        if (in_panel ? x->r.x > tab()->side_at.x && x->r.y > 130.0f : x->r.x + x->r.w < 300.0f)
            return 1;
    return 0;
}

/* The mouse goes to that button of the panel, at once. */
static void hand_to(const char *label)
{
    bn_text x;
    CHECK(written(label, 1, &x));
    bn_move(x.r.x + 10.0f, x.r.y + 6.0f);
}

/* It holds short of the runway, or it has lined up there: "Line up and wait" becomes "Leave the runway". */
static void lines_up(int up)
{
    v2_sbx_aircraft *a = desk_find("EIN12A");
    a->st = up ? SBX_ST_POSITION : SBX_ST_HOLD_SHORT;
    gw_copy(a->status, sizeof a->status, up ? "Lined up 28R" : "Holding short of 28R");
    desk_tell();
}

/* A press is for what was read there: a button that came by itself a moment ago was not, one that comes of what the person did was. With
 * so long between two frames. sbxui_press.c does this at random with the real simulation. */
static void what_was_read(double dt)
{
    const char *up = T(gui_sweatbox_action_line_up), *off = T(gui_sweatbox_action_leave_runway);
    char go[80];
    bn_text x, row;
    int n;
    scene(1360, 800, 15);
    snprintf(go, sizeof go, "%s", bn_fill(T(gui_sweatbox_action_take_off), "28R"));
    pick("EIN12A");
    bn_frame_s(dt);

    /* the mouse waits there, and it becomes another one: a moment before, or in the frame of the press */
    hand_to(up);
    bn_wait(1.0);
    lines_up(1);
    CHECK(strcmp(press_after(0.1), "") == 0 && tab()->line[0] == '\0');
    CHECK(bn_says(bn_fill(T(gui_sweatbox_aircraft_changed), up, off)));
    CHECK(dt > 0.1 || (strcmp(press_after(0.25), "") == 0 && tab()->line[0] == '\0')); /* that was a double click: still for the old one */
    CHECK(strcmp(press_after(0.6), "") != 0 || tab()->line[0] != '\0'); /* it was read by now */
    ctl_write(tab(), "");
    lines_up(0);
    bn_wait(1.0);
    lines_up(1);
    CHECK(strcmp(press_after(0.0), "") == 0 && tab()->line[0] == '\0');

    /* the hand was on its way when it changed */
    lines_up(0);
    bn_wait(1.0);
    bn_move(700.0f, 300.0f);
    bn_wait(0.5);
    lines_up(1);
    for (n = 0; n < 10 && !written(bn_ask(off), 1, &x); n++)
        bn_frames(1);
    hand_to(bn_ask(off));
    CHECK(strcmp(press_after(0.0), "") == 0 && tab()->line[0] == '\0');

    /* others change, and this one says the same */
    lines_up(0);
    bn_wait(1.0);
    hand_to(go);
    bn_wait(0.5);
    lines_up(1);
    CHECK(strcmp(press_after(0.0), "EIN12A: cto") == 0);
    bn_wait(1.0);

    /* another one is selected, and told something at once */
    lines_up(0);
    bn_wait(1.0);
    CHECK(written("EIN45P", 0, &x));
    bn_click(x.r.x + 20.0f, x.r.y + 6.0f);
    hand_to(go);
    CHECK(strcmp(press_after(0.0), "EIN45P: cto") == 0);

    /* a double click says it once */
    bn_wait(1.0);
    n = desk_sent();
    bn_press(0, 1);
    bn_press(0, 0);
    bn_wait(0.1);
    bn_press(0, 1);
    bn_press(0, 0);
    bn_frames(5);
    CHECK(desk_sent() == n + 1);

    /* a number is typed, and said with the button at once */
    pick("DLH4WN");
    click_in_panel("2150");
    bn_type("6000");
    hand_to(bn_fill(T(gui_sweatbox_action_feet), 6000));
    CHECK(strcmp(press_after(0.0), "DLH4WN: cm 6000") == 0);

    /* the row of another one comes to where its button was in the list */
    bn_move(700.0f, 300.0f);
    bn_wait(1.0);
    CHECK(written("EIN12A", 0, &x) && written(go, 0, &x));
    desk_forget(desk_find("EIN12A")->session);
    for (n = 0; n < 200 && written("EIN12A", 0, &row); n++)
        bn_frames(1);
    bn_move(x.r.x + 10.0f, x.r.y + 6.0f);
    CHECK(strcmp(press_after(0.0), "") == 0 && bn_says(bn_fill(T(gui_sweatbox_aircraft_changed), "EIN12A: %s", "EIN45P: %s")));
    bn_frame_s(1.0 / 60.0);
    bn_close();
}

/* 3. Going back in time: what was said after that was not said. */
static void back_in_time(void)
{
    const uint64_t id = 1000u;
    const char *cs;
    scene(1360, 800, 15);
    cs = desk_ac[0].callsign;
    pick(cs);
    bn_type("say hello");
    bn_key(NK_KEY_ENTER);
    bn_type("fh 250");
    bn_key(NK_KEY_ENTER);
    bn_wait(0.3);
    CHECK(ctl_told_of(tab(), id) != NULL && strcmp(ctl_told_of(tab(), id)->line, "fh 250") == 0);
    desk_session[0].elapsed_s -= 30;
    tell();
    CHECK(ctl_told_of(tab(), id) == NULL);
    desk_session[0].elapsed_s += 60; /* time goes on, another way */
    tell();
    CHECK(ctl_told_of(tab(), id) == NULL);
    bn_close();
}

/* The runway for the next arrival is the one that somebody was told last, until that is undone. */
static void runway_told_last(void)
{
    static const struct { const char *cs, *line; } SAID[] = {{"EIN12A", "app 10r"}, {"EIN12A", "fh 250"}, {"EIN12A", "app 28r"}};
    v2_sbx_aircraft *a;
    char first[SBX_NAME_MAX + 1];
    size_t i;
    scene(1360, 800, 15);
    a = desk_find("EIN12A");
    a->on_ground = 0;
    a->st = SBX_ST_FLYING;
    a->alt_ft = 5000;
    a->runway[0] = a->arr[0] = '\0';
    a->fms = 0;
    tell();
    pick("EIN12A");
    snprintf(first, sizeof first, "%s", tab()->act->in_use[0]);
    for (i = 0; i < sizeof SAID / sizeof *SAID; i++) {
        bn_type(SAID[i].line);
        bn_key(NK_KEY_ENTER);
        bn_wait(0.3);
        CHECK(strcmp(tab()->act->in_use[0], i < 2u ? "10R" : "28R") == 0);
        desk_session[0].elapsed_s += 30;
        tell();
    }
    a = desk_find("EIABC"); /* a light one, and those do not say where the airliners land, nor the other way round */
    CHECK(a->weight == 'S' && !a->on_ground);
    a->arr[0] = '\0';
    a->fms = 0;
    tell();
    pick("EIABC");
    bn_type("app 10l");
    bn_key(NK_KEY_ENTER);
    bn_wait(0.3);
    CHECK(strcmp(tab()->act->in_use[0], "28R") == 0 && strcmp(tab()->act->in_use[1], "10L") == 0);
    desk_session[0].elapsed_s -= 45; /* before "app 28r" */
    tell();
    CHECK(strcmp(tab()->act->in_use[0], "10R") == 0);
    desk_session[0].elapsed_s -= 60; /* before all of them */
    tell();
    CHECK(strcmp(tab()->act->in_use[0], first) == 0 && strcmp(first, "10R") != 0);
    bn_close();
}

/* 4. A row of the list of one in the air that waits: how long, and its button, beside each other at any width. */
static void row_in_the_air(void)
{
    v2_sbx_aircraft *a;
    int w;
    scene(1360, 800, 15);
    a = desk_find("DLH4WN");
    a->waits = V2_SBX_WAITS_YOU;
    a->waits_s = (int32_t)desk_session[0].elapsed_s - 117;
    gw_copy(a->status, sizeof a->status, "Final 28R, 6.1 nm");
    tell();
    bn_wait(0.5);
    for (w = 200; w < 420; w += 5) {
        tab()->list_w = (float)w;
        bn_frames(3);
        CHECK(bn_crossed() == 0 && bn_cut_text() == 0);
    }
    CHECK(bn_sees("1:57"));
    bn_close();
}

/* Words that must not be cut, at every scale that a screen has: the runway of a clearance, and what a long status ends with. */
static void whole_words(void)
{
    static const float SCALE[] = {1.0f, 1.1f, 1.25f, 1.33f, 1.5f, 1.75f, 2.0f, 2.25f};
    v2_sbx_aircraft *a;
    bn_text x;
    size_t i;
    int n;
    for (i = 0; i < sizeof SCALE / sizeof SCALE[0]; i++) {
        bn_open(1024, 640, SCALE[i], "");
        bn_net(SBW_ONLINE, NULL);
        desk_scene(15);
        a = desk_find("DLH4WN");
        gw_copy(a->status, sizeof a->status, "Heading 250, cleared ILS 28R, cleared to land");
        a->cleared_land = 1;
        bn_frames(8);
        bn_wait(0.5);
        CHECK(bn_find(bn_fill(T(gui_sweatbox_action_take_off), "28R"), 1, 0, &x));
        pick("DLH4WN");
        for (n = 0; bn_find("land", 0, n, &x) && (x.r.x < tab()->side_at.x || x.r.y > 160.0f); n++) {}
        CHECK(x.r.x >= tab()->side_at.x && x.r.y < 160.0f && strstr(x.text, "land") != NULL); /* in the panel, in two lines */
        CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
        bn_close();
    }
}

/* The menu says the numbers that are typed in the panel together with what is chosen, as its buttons do. */
static void numbers_in_the_menu(void)
{
    char z[120];
    int n;
    scene(1360, 800, 15);
    pick("DLH4WN");
    n = desk_sent();
    gw_copy(tab()->alt, sizeof tab()->alt, "4000");
    gw_copy(tab()->spd, sizeof tab()->spd, "200");
    bn_frames(3);
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_aircraft_more))));
    bn_wait(0.5);
    snprintf(z, sizeof z, "%s", bn_fill(T(gui_sweatbox_action_say_as), bn_fill(T(gui_sweatbox_action_feet), 4000), "200"));
    snprintf(z, sizeof z, "%s", bn_fill(T(gui_sweatbox_action_with_numbers), z, T(gui_sweatbox_action_present_heading)));
    CHECK(bn_sees(z) && bn_cut_text() == 0); /* the command gives way to it */
    bn_wait(1.0); /* the hint is about the instruction, which is Direct to there, and not about the speed */
    CHECK(strcmp(tab()->tip, "dct ") == 0);
    bn_type("fph");
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(desk_sent() == n + 3 && strcmp(desk_line(n), "DLH4WN: fph") == 0 && strcmp(desk_line(n + 1), "DLH4WN: cm 4000") == 0 && strcmp(desk_line(n + 2), "DLH4WN: spd 200") == 0);
    CHECK(tab()->alt[0] == '\0' && tab()->spd[0] == '\0'); /* they were said */
    gw_copy(tab()->spd, sizeof tab()->spd, "180");
    bn_frames(3);
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_aircraft_more))));
    bn_wait(0.5);
    bn_type("dct");
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(desk_sent() == n + 3 && strcmp(tab()->line, "spd 180; dct ") == 0 && tab()->spd[0] == '\0'); /* the fix is still to come */
    bn_close();
}

/* 5. The numbers: what Enter sends, and what it says when one of them is none. */
static void numbers(void)
{
    int n;
    scene(1360, 800, 15);
    pick("DLH4WN");
    n = desk_sent();
    click_in_panel("2150");
    bn_type("60"); /* sixty what? */
    bn_key(NK_KEY_ENTER);
    bn_frames(3);
    CHECK(desk_sent() == n && bn_says(T(gui_sweatbox_aircraft_bad_altitude)));
    CHECK(strcmp(tab()->alt, "60") == 0); /* to be corrected */
    bn_type("00");
    CHECK(strcmp(tab()->alt, "6000") == 0);
    /* another one is selected with the number filled in: it was for the first */
    pick("UAE161");
    CHECK(tab()->alt[0] == '\0');
    bn_key(NK_KEY_ENTER);
    bn_frames(3);
    CHECK(desk_sent() == n);
    bn_type("fh 250"); /* and what is typed then is a command again, not an altitude */
    CHECK(tab()->alt[0] == '\0' && strcmp(tab()->line, "fh 250") == 0);
    bn_chord(GK_ESC, 0);
    /* one right, one wrong: nothing goes, not one half of it */
    pick("DLH4WN");
    gw_copy(tab()->hdg, sizeof tab()->hdg, "250");
    click_in_panel("2150");
    bn_type("60");
    bn_key(NK_KEY_ENTER);
    bn_frames(3);
    CHECK(desk_sent() == n && strcmp(tab()->hdg, "250") == 0 && strcmp(tab()->alt, "60") == 0);
    bn_type("00");
    bn_key(NK_KEY_ENTER);
    bn_frames(3);
    CHECK(desk_sent() == n + 2 && strcmp(desk_line(-2), "DLH4WN: fh 250") == 0 && strcmp(desk_last(), "DLH4WN: cm 6000") == 0);
    CHECK(tab()->hdg[0] == '\0' && tab()->alt[0] == '\0');
    bn_close();
}

/* 6. What was being written is not lost when a button needs the field. */
static void a_line_begun(void)
{
    scene(1360, 800, 15);
    pick("EIN12A");
    bn_type("remarks student on the third lesson");
    CHECK(bn_click_on("2201") && strcmp(tab()->line, "sq ") == 0);
    bn_key(NK_KEY_UP);
    CHECK(strcmp(tab()->line, "remarks student on the third lesson") == 0);
    bn_close();
}

/* 7. The form for the circuit was opened for one: the next one selected has its buttons, not a form that somebody left. */
static void form_of_another(void)
{
    bn_text x;
    scene(1360, 800, 15);
    pick("EIXYZ");
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_enter_pattern))));
    CHECK(tab()->act->form && bn_find(T(gui_sweatbox_aircraft_part_final), 1, 0, &x));
    pick("UAE161");
    CHECK(!tab()->act->form && !bn_find(T(gui_sweatbox_aircraft_part_final), 1, 0, &x));
    bn_close();
}

/* 8. A way that was clicked on the map for one, and not sent; then another one is selected. A double click on the first selects it, and
 * its line is there again: that is not the double click that sends a way. */
static void double_click_selects(void)
{
    const v2_sbx_aircraft *a;
    double x, y;
    int n;
    scene(1360, 800, 15);
    pick("SAS1Q");
    sbc_fit_airport(tab()->c);
    bn_wait(0.5);
    bn_type("taxi k");
    sbv_screen(sbc_view(tab()->c), sbc_xy(tab()->c, desk_at(-1000.0, 1650.0)), &x, &y);
    bn_click((float)x, (float)y);
    bn_wait(0.6);
    CHECK(tab()->planned == 1 && strncmp(tab()->line, "taxi k", 6) == 0);
    pick("EIDEF");
    CHECK(tab()->line[0] == '\0');
    n = desk_sent();
    a = desk_find("SAS1Q");
    sbv_screen(sbc_view(tab()->c), sbc_xy(tab()->c, ctl_pose_of(tab(), a->session)->at), &x, &y);
    bn_click((float)x, (float)y);
    bn_click((float)x, (float)y);
    bn_wait(0.5);
    CHECK(tab()->sel == a->session && strncmp(tab()->line, "taxi k", 6) == 0 && desk_sent() == n);
    bn_close();
}

void at_the_wrong_moment(void)
{
    enter_after_a_click();
    menu_and_time();
    what_was_read(1.0 / 60.0);
    what_was_read(0.2);
    back_in_time();
    runway_told_last();
    row_in_the_air();
    whole_words();
    numbers();
    numbers_in_the_menu();
    a_line_begun();
    form_of_another();
    double_click_selects();
}
