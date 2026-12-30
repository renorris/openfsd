/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The IFR clearance in the panel of an aircraft, at the invented airport XXDB (tests/unit/nav_world.h) with the real simulation: the
 * button while there is none, the form by keyboard alone and with the mouse alone, what comes of it in the air, corrections, what a
 * controller has entered, refusals, and small windows. SBXUI_ONLY=clear runs this alone. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench.h"
#include "desk.h"
#include "gui/input.h"
#include "gui/ui_sbxact.h"
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"
#include "sbxui.h"
#include "text/gui.h"
#include "text/sweatbox.h"
#include "../unit/nav_world.h"

static const char *shots;
static sbx_apt apt;

static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

static void away(void) /* the mouse, to where nothing is */
{
    bn_move(500.0f, 300.0f);
    bn_frames(3);
}

static void shot(const char *name)
{
    char z[600];
    int cut, crossed, even;
    away();
    cut = bn_cut_text();
    crossed = bn_crossed();
    even = control_in_line();
    if (cut || crossed || !even)
        printf("%s: %d cut, %d crossed%s\n", name, cut, crossed, even ? "" : ", not in line");
    CHECK(cut == 0 && crossed == 0 && even);
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/clear-%s.png", shots, name);
    (void)bn_shot(z);
}

static void hear(void *ctx, const char *line) { gw_copy(ctx, 400, line); }

/* In the simulation itself, as if somebody else had said it. */
static void there(uint32_t id, const char *line)
{
    char last[400] = "";
    int ok = sbx_sim_command(desk_sim(), id, line, hear, last) == 0;
    CHECK(ok);
    if (!ok)
        printf("%s: %s\n", line, last);
    bn_wait(1.5);
}

/* A session at XXDB with an aircraft on a stand that filed LUMI1A, selected. */
static void open_at(int w, int h, float scale, int data)
{
    char err[200] = "";
    v2_sbx_session *s;
    bn_open(w, h, scale, "");
    desk_scene(0);
    desk_fly(1.0);
    s = &desk_session[0];
    CHECK(sbx_sim_set_airport(desk_sim(), &apt, err, sizeof err) == 0);
    gw_copy(s->icao, sizeof s->icao, apt.icao);
    gw_copy(s->airport, sizeof s->airport, apt.icao);
    gw_copy(s->name, sizeof s->name, "Lesson");
    desk_airport(&apt);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    if (data) {
        const sbx_nav *n = nav_world();
        buf b;
        CHECK(n != NULL);
        buf_init(&b, SBX_NAV_FILE_MAX);
        CHECK(sbx_nav_write(n, &b) == 0);
        desk_shelve(V2_SBX_F_NAVDATA, "XXDB 2601", (const char *)b.p, b.len);
        CHECK(desk_navdata("XXDB 2601", 0) == 0);
        buf_free(&b);
        sbx_nav_drop(n);
    }
    bn_wait(1.0);
}

/* An aircraft on a stand that filed LUMI1A, selected; its number in the simulation. */
static uint32_t one(void)
{
    uint32_t id;
    there(0, "add i l j @S1 A320");
    id = (uint32_t)(desk_ac[0].session - 1000u);
    there(id, "rename EIN123");
    there(id, "fp a320 340 xxdb lumi1a lumix ux14 banor xxna");
    ctl_select(tab(), desk_ac[0].session, 1);
    bn_wait(0.5);
    return id;
}

/* What a person does, counted. */
static int keys, clicks;

static void key(int k)
{
    bn_key(k);
    bn_frames(2);
    keys++;
}

static void tabs(int n)
{
    while (n-- > 0)
        key(NK_KEY_TAB);
}

static void types(const char *z)
{
    bn_type(z);
    bn_frames(1);
    keys += (int)strlen(z);
}

static void ctrl_l(void)
{
    bn_chord('L', GK_MOD_CMD);
    bn_frames(3);
    keys++;
}

static void press(const char *z)
{
    CHECK(bn_click_on(z));
    bn_frames(3);
    clicks++;
}

static int is_open(void) { return ctl_clear_open(tab(), tab()->sel); }
static int at(void) { return sbw_focused(bn_w) - EDIT_CLEARANCE; } /* the field that has the keyboard */
static const char *clr(void) { return desk_find("EIN123")->clr; }
static scl_form *draft(void)
{
    int i;
    for (i = 0; i < DRAFTS && tab()->act->clearing[i].ac != tab()->sel; i++) {}
    CHECK(i < DRAFTS);
    return &tab()->act->clearing[i < DRAFTS ? i : 0].now;
}

static void field(int which, const char *z)
{
    sbw_focus(bn_w, EDIT_CLEARANCE + which, 1);
    bn_frames(2);
    CHECK(at() == which);
    if (z[0] == '\0')
        bn_key(NK_KEY_BACKSPACE);
    else
        bn_type(z);
    bn_frames(2);
}

/* What the instructor would see that it says: the last line sent, and the aircraft has it. */
static void given(const char *line)
{
    char want[400];
    snprintf(want, sizeof want, "EIN123: clr %s", line);
    bn_wait(1.5);
    CHECK(strcmp(desk_last(), want) == 0);
    if (strcmp(desk_last(), want) != 0)
        printf("sent \"%s\", not \"%s\"\n", desk_last(), want);
    CHECK(!is_open() && at() < 0);
}

/* The three clearances that are given most, without the mouse. How many keys each takes is in docs/client.md. */
static void by_keyboard(void)
{
    uint32_t id;
    open_at(1360, 860, 1.0f, 1);
    id = one();
    CHECK(desk_find("EIN123")->clearance == V2_SBX_CLR_WAITS && bn_sees(bn_ask(T(gui_sweatbox_clearance_open))));
    CHECK(!bn_sees(T(gui_sweatbox_clearance_none))); /* nobody here has one, so this may not be about clearances */
    shot("none");
    /* as filed, by the SID, a squawk code */
    keys = 0;
    ctrl_l();
    CHECK(is_open() && at() == SCL_ALTITUDE);
    CHECK(strcmp(draft()->departure[SCL_SID], "LUMI1A.LUMIX") == 0 && scl_up(draft()) == SCL_VIA);
    CHECK(bn_says(bn_fill(T(gui_sweatbox_clearance_does_via), "5000 ft", "LUMI1A"))); /* where the airport's initial climb ends */
    key(NK_KEY_TAB);
    types("4321");
    key(NK_KEY_ENTER);
    given("sid LUMI1A.LUMIX cvia sq 4321");
    CHECK(keys == 7);
    CHECK(desk_find("EIN123")->squawk == 4321 && desk_find("EIN123")->clearance == V2_SBX_CLR_GIVEN);
    CHECK(!bn_sees(bn_ask(T(gui_sweatbox_clearance_open)))); /* one line now, */
    CHECK(bn_sees("LUMI1A.LUMIX") && bn_sees("4321"));
    shot("given");

    /* the USA's order, and an altitude */
    there(id, "clr off");
    sbw_conf_set(bn_w, "clearance.words", "us");
    keys = 0;
    ctrl_l();
    types("10000");
    tabs(4);
    CHECK(at() == SCL_SQUAWK);
    types("4322");
    CHECK(bn_says(bn_fill(T(gui_sweatbox_clearance_does_via), "FL100", "LUMI1A")));
    key(NK_KEY_ENTER);
    given("sid LUMI1A.LUMIX cvia 10000 sq 4322");
    CHECK(keys == 15);

    /* all that there is in one from the USA */
    there(id, "clr off");
    keys = 0;
    ctrl_l();
    types("100");
    tabs(1);
    types("350");
    tabs(1);
    types("10");
    tabs(1);
    types("124.3");
    tabs(1);
    types("4323");
    shot("full");
    key(NK_KEY_ENTER);
    given("sid LUMI1A.LUMIX cvia 10000 expect 35000 10 sq 4323 freq 124.3");
    CHECK(keys == 23);

    /* the order of the fields, there and back, by both words */
    {
        static const int ICAO[] = {SCL_ALTITUDE, SCL_SQUAWK, SCL_EXPECT, SCL_MINUTES, SCL_FREQUENCY, SCL_TO, SCL_RUNWAY, SCL_DEPARTURE, SCL_ROUTE},
                         US[] = {SCL_ALTITUDE, SCL_EXPECT, SCL_MINUTES, SCL_FREQUENCY, SCL_SQUAWK, SCL_TO, SCL_RUNWAY, SCL_DEPARTURE, SCL_ROUTE};
        int k, i;
        for (k = 0; k < 2; k++) {
            sbw_conf_set(bn_w, "clearance.words", k ? "us" : "icao");
            ctrl_l();
            for (i = 0; i < 9; i++) {
                CHECK(at() == (k ? US[i] : ICAO[i]));
                tabs(1);
            }
            bn_hold(NK_KEY_SHIFT, 1);
            for (i = 9; i-- > 0;) {
                tabs(1);
                CHECK(at() == (k ? US[i] : ICAO[i]));
            }
            bn_hold(NK_KEY_SHIFT, 0);
            bn_chord(GK_ESC, 0);
            bn_frames(3);
            CHECK(!is_open());
        }
        sbw_conf_set(bn_w, "clearance.words", "");
    }

    /* the arrows: an altitude higher and lower, another SID */
    there(id, "clr off");
    ctrl_l();
    key(NK_KEY_UP);
    CHECK(strcmp(draft()->altitude, "FL60") == 0);
    key(NK_KEY_DOWN);
    key(NK_KEY_DOWN);
    CHECK(strcmp(draft()->altitude, "4500") == 0);
    sbw_focus(bn_w, EDIT_CLEARANCE + SCL_DEPARTURE, 1);
    bn_frames(2);
    key(NK_KEY_DOWN);
    CHECK(strcmp(draft()->departure[SCL_SID], "LUMI1A.TEVKA") == 0);
    key(NK_KEY_UP);
    CHECK(strcmp(draft()->departure[SCL_SID], "LUMI1A.LUMIX") == 0);
    bn_close();
}

/* The same with the mouse alone; and the choices. */
static void by_mouse(void)
{
    int code;
    bn_text x;
    open_at(1360, 860, 1.0f, 1);
    (void)one();
    clicks = 0;
    press(bn_ask(T(gui_sweatbox_clearance_open)));
    CHECK(is_open());
    press(T(gui_sweatbox_clearance_free_code));
    code = atoi(draft()->squawk);
    CHECK(strlen(draft()->squawk) == 4 && sbx_code_kind(code) == SBX_CODE_FREE);
    press(T(gui_sweatbox_clearance_free_code)); /* another one */
    CHECK(atoi(draft()->squawk) != code);
    clicks--;
    code = atoi(draft()->squawk);
    press(T(gui_sweatbox_clearance_give));
    bn_wait(1.5);
    CHECK(clicks == 3 && !is_open() && (int)desk_find("EIN123")->squawk == code);

    /* the line opens it again: nothing is another yet */
    CHECK(bn_find(bn_fill(T(gui_sweatbox_clearance_cleared), ""), 0, 0, &x));
    bn_click(x.r.x + 20.0f, x.r.y + 5.0f);
    bn_wait(0.6);
    CHECK(is_open() && bn_sees(T(gui_sweatbox_clearance_amend)) && !bn_sees(T(gui_sweatbox_clearance_give)));
    CHECK(bn_sees(T(gui_sweatbox_clearance_open)) == 0);
    /* the list of SIDs hangs over it; a press beside it closes that and does nothing else */
    CHECK(bn_find("LUMI1A.LUMIX", 1, 0, &x));
    bn_click(1334.0f, x.r.y + 6.0f);
    bn_frames(3);
    CHECK(tab()->act->clearing[0].list && bn_sees("BANO1B"));
    shot("list");
    CHECK(bn_find("BANO1B", 1, 0, &x));
    bn_click(x.r.x + 5.0f, x.r.y + 5.0f);
    bn_frames(3);
    CHECK(!tab()->act->clearing[0].list && strcmp(draft()->departure[SCL_SID], "BANO1B") == 0);
    CHECK(bn_says(bn_fill(T(gui_sweatbox_clearance_does_top), "BANO1B")));
    /* no SID: vectors, then direct to a fix */
    press(T(gui_sweatbox_clearance_by_vectors));
    CHECK(at() == SCL_DEPARTURE && scl_by(draft()) == SCL_VECTORS && scl_up(draft()) == SCL_MAINTAIN);
    CHECK(!bn_sees(T(gui_sweatbox_clearance_cancel)));
    press(T(gui_sweatbox_clearance_by_direct));
    CHECK(scl_by(draft()) == SCL_DIRECT);
    press(T(gui_sweatbox_clearance_via)); /* that needs a SID */
    CHECK(scl_by(draft()) == SCL_SID && scl_up(draft()) == SCL_VIA && at() == SCL_DEPARTURE);
    press(T(gui_sweatbox_clearance_unrestricted));
    CHECK(scl_up(draft()) == SCL_UNRESTRICTED && at() == SCL_ALTITUDE);
    press(T(gui_sweatbox_clearance_amend)); /* grey: it needs an altitude, and says so */
    CHECK(is_open() && bn_says(T(gui_sweatbox_off_clearance)));
    bn_move(1100.0f, 380.0f);
    bn_wheel(1.0f);
    bn_frames(2);
    CHECK(draft()->altitude[0] != '\0');
    press(T(gui_sweatbox_clearance_close));
    CHECK(!is_open());
    bn_close();
}

/* The restrictions to cancel, what is wrong, what the server refuses, and what is kept. */
static void mistakes(void)
{
    int n;
    open_at(1360, 860, 1.0f, 1);
    (void)one();
    ctrl_l();
    field(SCL_ALTITUDE, "10000");
    CHECK(bn_click_on(T(gui_sweatbox_clearance_cancel)));
    bn_frames(3);
    CHECK(at() == SCL_NO_ALTS);
    bn_type("db402");
    bn_frames(2);
    CHECK(bn_says(bn_fill(T(gui_sweatbox_clearance_does_less), "FL100", "LUMI1A")));
    field(SCL_SQUAWK, "4381");
    n = desk_sent();
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(desk_sent() == n && is_open() && at() == SCL_SQUAWK); /* nothing was sent, and it is said why */
    shot("wrong");
    /* another aircraft, and back: it is there as it was. Esc closes it, and keeps it as well */
    there(0, "add i l j @S2 A320");
    CHECK(tab()->v->nac == 2);
    ctl_select(tab(), desk_ac[1].session, 1);
    bn_wait(0.5);
    CHECK(!is_open());
    ctl_select(tab(), desk_ac[0].session, 1);
    bn_wait(0.5);
    CHECK(is_open() && strcmp(draft()->squawk, "4381") == 0);
    field(SCL_SQUAWK, "4321");
    bn_chord(GK_ESC, 0);
    bn_frames(3);
    CHECK(!is_open() && at() < 0);
    ctrl_l();
    CHECK(is_open() && strcmp(draft()->altitude, "10000") == 0 && strcmp(draft()->no_alts, "DB402") == 0 && strcmp(draft()->squawk, "4321") == 0);
    /* a fix that only the server can tell is wrong: it is open again, with all that was typed */
    field(SCL_NO_ALTS, "kugan");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.5);
    CHECK(is_open() && clr()[0] == '\0' && desk_find("EIN123")->squawk != 4321);
    CHECK(strcmp(draft()->no_alts, "KUGAN") == 0 && strcmp(draft()->squawk, "4321") == 0);
    CHECK(tab()->toast_on && tab()->toast.line[0] != '\0');
    field(SCL_NO_ALTS, "db402");
    CHECK(!tab()->toast_on); /* that is over */
    bn_key(NK_KEY_ENTER);
    given("sid LUMI1A.LUMIX cvia 10000 xalt DB402 sq 4321");
    CHECK(bn_sees(T(gui_sweatbox_clearance_none))); /* now the list says it of the other one, */
    CHECK(sct_match(&desk_ac[1], "clearance") && !sct_match(&desk_ac[0], "clearance")); /* and finds it */
    shot("others");
    /* nothing is another: Enter closes it, nothing is sent */
    ctrl_l();
    n = desk_sent();
    bn_key(NK_KEY_ENTER);
    bn_frames(3);
    CHECK(desk_sent() == n && !is_open());
    /* the flight plan as text needs the place */
    ctrl_l();
    bn_chord('E', GK_MOD_CMD);
    bn_frames(3);
    CHECK(!is_open() && ctl_filed_open(tab(), tab()->sel));
    bn_close();
}

/* What a controller has entered in the program that they control with: it is there before the instructor types; later it is a hint. */
static void entered(void)
{
    char z[120];
    uint32_t id;
    open_at(1360, 860, 1.0f, 1);
    id = one();
    desk_entered("EIN123", 4322, 7000);
    bn_wait(1.0);
    keys = 0;
    ctrl_l();
    CHECK(strcmp(draft()->squawk, "4322") == 0 && strcmp(draft()->altitude, "FL70") == 0);
    key(NK_KEY_ENTER);
    given("sid LUMI1A.LUMIX cvia FL70 sq 4322");
    CHECK(keys == 2);
    desk_entered("EIN123", 4325, 7000);
    bn_wait(1.0);
    snprintf(z, sizeof z, "%s", bn_fill(T(sweatbox_clearance_say_squawk), 4325));
    CHECK(bn_sees(bn_fill(T(gui_sweatbox_clearance_differs), z)));
    shot("differs");
    ctrl_l();
    CHECK(strcmp(draft()->squawk, "4322") == 0); /* what it is cleared for stays, until somebody says so: */
    CHECK(bn_click_on(bn_fill(T(gui_sweatbox_clearance_differs), z)));
    bn_frames(3);
    CHECK(strcmp(draft()->squawk, "4325") == 0);
    bn_key(NK_KEY_ENTER);
    bn_frames(2);
    bn_wait(1.5);
    if (is_open()) { /* no field had the keyboard after the click */
        CHECK(bn_click_on(T(gui_sweatbox_clearance_amend)));
        bn_frames(2);
    }
    given("sq 4325");
    /* while it is open, what nobody has typed in follows; what somebody has does not */
    there(id, "clr off");
    desk_entered("EIN123", 0, 0);
    bn_wait(1.0);
    ctrl_l();
    field(SCL_ALTITUDE, "9000");
    desk_entered("EIN123", 4326, 8000);
    bn_wait(1.0);
    CHECK(strcmp(draft()->squawk, "4326") == 0 && strcmp(draft()->altitude, "9000") == 0);
    bn_close();
}

/* In the air, without navigation data, and with a server that knows no clearances. */
static void elsewhere(void)
{
    open_at(1360, 860, 1.0f, 1);
    there(0, "add i l j 28R 12 A320");
    there((uint32_t)(desk_ac[0].session - 1000u), "rename EIN123");
    ctl_select(tab(), desk_ac[0].session, 1);
    bn_wait(0.5);
    CHECK(!desk_find("EIN123")->on_ground && !bn_sees(bn_ask(T(gui_sweatbox_clearance_open)))); /* nothing in the panel asks for it */
    ctrl_l();
    CHECK(is_open() && scl_up(draft()) == SCL_MAINTAIN);
    bn_type("6000");
    bn_frames(2);
    shot("air");
    bn_key(NK_KEY_ENTER);
    given("cm 6000");
    CHECK(desk_find("EIN123")->want_alt == 6000 || strstr(desk_find("EIN123")->todo, "60") != NULL);
    bn_close();

    open_at(1360, 860, 1.0f, 0);
    (void)one();
    ctrl_l();
    CHECK(is_open() && scl_by(draft()) == SCL_NOT_SAID && scl_up(draft()) == SCL_MAINTAIN); /* no SID is known, so none is there */
    field(SCL_DEPARTURE, "lumi1a");
    CHECK(bn_says(T(sweatbox_clearance_no_data)));
    field(SCL_DEPARTURE, "");
    field(SCL_ALTITUDE, "");
    bn_type("5000");
    bn_key(NK_KEY_TAB);
    bn_frames(2);
    bn_type("4321");
    bn_frames(2);
    shot("nodata");
    bn_key(NK_KEY_ENTER);
    given("cm 5000 sq 4321");
    bn_close();

    open_at(1360, 860, 1.0f, 1);
    desk_old = 1;
    (void)one();
    CHECK(desk_find("EIN123")->clearance == V2_SBX_CLR_OLD);
    CHECK(!bn_sees(bn_ask(T(gui_sweatbox_clearance_open))));
    ctrl_l();
    CHECK(!is_open() && bn_says(T(gui_sweatbox_clearance_old_server)));
    bn_close();
}

/* A window as small as one can be, and a large one: everything of the form is on the screen, and nothing moves when it is given. */
static void sizes(int w, int h, float scale, const char *name)
{
    char z[60];
    bn_text x, y;
    float push;
#define SHOT(what) (snprintf(z, sizeof z, "%s-%s", name, what), shot(z))
    open_at(w, h, scale, 1);
    (void)one();
    CHECK(bn_find(bn_ask(T(gui_sweatbox_action_push)), 1, 0, &x));
    push = x.r.y;
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_clearance_open))));
    bn_frames(3);
    field(SCL_SQUAWK, "4321");
    SHOT("short");
    field(SCL_TO, "lumix");
    field(SCL_ALTITUDE, "10000");
    field(SCL_EXPECT, "fl350");
    field(SCL_MINUTES, "10");
    field(SCL_FREQUENCY, "124.3");
    SHOT("full");
    CHECK(bn_click_on(T(gui_sweatbox_clearance_cancel)));
    bn_frames(3);
    field(SCL_NO_ALTS, "db402");
    CHECK(bn_find(T(gui_sweatbox_clearance_give), 1, 0, &y) && y.r.y + y.r.h < bn_window().h - 44.0f);
    SHOT("cancel");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.5);
    CHECK(!is_open());
    ctl_forgive(tab(), tab()->sel);
    SHOT("given");
    CHECK(bn_find(bn_ask(T(gui_sweatbox_action_push)), 1, 0, &x) && x.r.y >= push - 1.0f);
    bn_close();
#undef SHOT
}

void the_clearance(const char *to)
{
    shots = to;
    CHECK(nav_world_apt(&apt) == 0);
    by_keyboard();
    by_mouse();
    mistakes();
    entered();
    elsewhere();
    sizes(900, 560, 1.0f, "low");
    sizes(1700, 1200, 1.5f, "large");
    sbx_apt_free(&apt);
}
