/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The wind in the sweatbox window: its button in the row at the top, and the panel that hangs under it. See sbxui.c. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "bench.h"
#include "desk.h"
#include "gui/input.h"
#include "gui/ui_sbxctl.h"
#include "sbxui.h"
#include "text/gui.h"

static const char *shots;

static void shot(const char *name)
{
    char z[600];
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/%s.png", shots, name);
    CHECK(bn_shot(z) == 0);
}

static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

/* A window whose session has aircraft of the simulation, and its weather: 0, or why there is none (V2_SBX_WIND_*). */
static void scene(int w, int h, int lack)
{
    bn_open(w, h, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(12);
    bn_frames(8);
    desk_fly(1.0);
    desk_weather(lack);
    bn_wait(2.2);
}

/* What the button says while the map is there: the active runway and the wind, or in a small window the wind alone. */
static const char *button(const char *icao)
{
    char rw[SBX_NAME_MAX + 1];
    const char *z = ctl_wind_at(tab(), icao), *both;
    z = z[0] != '\0' ? z : T(gui_sweatbox_wind_calm);
    ctl_active(tab(), icao, rw);
    both = bn_fill(T(gui_sweatbox_wind_runway), rw, z);
    return rw[0] != '\0' && bn_count(both) > 0 ? both : z;
}

static void open_it(void)
{
    CHECK(tab()->menu == MENU_SHUT);
    CHECK(bn_click_on(button(tab()->s->icao)));
    bn_frames(3);
    CHECK(tab()->menu == MENU_WIND);
}

/* The field in that column of the row that begins with these words. */
static void at_field(const char *row, int col, float *x, float *y)
{
    bn_text t;
    int i, found = 0;
    for (i = 0; !found && bn_find(row, 1, i, &t); i++)
        found = t.r.x >= tab()->menu_at.x - 340.0f && t.r.y > 60.0f && t.r.x < tab()->menu_at.x + 60.0f;
    CHECK(found);
    *x = t.r.x + 68.0f + 31.0f + 68.0f * (float)col;
    *y = t.r.y + t.r.h / 2.0f;
}

static void click_field(const char *row, int col)
{
    float x, y;
    at_field(row, col, &x, &y);
    bn_click(x, y);
    bn_frames(2);
}

static void put(const char *row, int col, const char *z)
{
    click_field(row, col);
    bn_type(z);
    bn_frames(2);
}

static const ctl_wind_row *row_at(uint32_t ft)
{
    const ctl_wind *w = &tab()->wind;
    unsigned i = 0;
    while (i < w->n && w->row[i].ft != ft)
        i++;
    CHECK(i < w->n);
    return &w->row[i < w->n ? i : 0];
}

static int blows(uint32_t ft, const char *dir, const char *kt)
{
    const ctl_wind_row *r = row_at(ft);
    return strcmp(r->now[0], dir) == 0 && strcmp(r->now[1], kt) == 0;
}

static int plain(void) { return bn_cut_text() == 0 && bn_crossed() == 0 && bn_dots() == 0; }

static void what_it_shows(void)
{
    static const int size[][2] = {{1360, 800}, {900, 560}};
    static const char *const LEVEL[] = {"FL180", "FL240", "FL300", "FL340", "FL390"};
    char name[40];
    size_t i, k;
    for (i = 0; i < 2; i++) {
        scene(size[i][0], size[i][1], 0);
        CHECK(strcmp(tab()->s->wind, "280/12G24") == 0 || tab()->s->wind[0] != '\0');
        open_it();
        CHECK(plain());
        CHECK(bn_sees(T(gui_sweatbox_wind_ground)) && bn_sees(T(gui_sweatbox_wind_from)) && bn_sees(T(gui_sweatbox_wind_gusts)));
        for (k = 0; k < sizeof LEVEL / sizeof LEVEL[0]; k++)
            CHECK(bn_count(LEVEL[k]) >= 1);
        CHECK(bn_says(bn_fill(T(gui_sweatbox_wind_feet), 3000)) && bn_says(bn_fill(T(gui_sweatbox_wind_feet), 12000)));
        CHECK(bn_says(bn_fill(T(gui_sweatbox_wind_ages), 7, 20)));
        CHECK(tab()->wind.n == 10 && !row_at(30000)->hand && row_at(30000)->text[0][0] == '\0'); /* grey: the fields are empty */
        CHECK(bn_count(row_at(30000)->now[1]) >= 1);
        snprintf(name, sizeof name, "wind-%d", size[i][0]);
        shot(name);
        /* all of it is in the window */
        CHECK(bn_find(T(gui_sweatbox_wind_none), 1, 0, NULL));
        /* the keyboard is its own now, and Esc gives it back */
        CHECK(sbw_focused(bn_w) == EDIT_WIND);
        bn_chord(GK_ESC, 0);
        bn_frames(3);
        CHECK(tab()->menu == MENU_SHUT && sbw_focused(bn_w) == EDIT_CMD);
        /* a click beside it shuts it, and does nothing else */
        open_it();
        k = (size_t)desk_sent();
        bn_click((float)size[i][0] * 0.3f + 30.0f, (float)size[i][1] * 0.6f);
        bn_frames(3);
        CHECK(tab()->menu == MENU_SHUT);
        CHECK((size_t)desk_sent() == k);
        CHECK(tab()->sel == 0);
        bn_close();
    }
}

static void by_hand(void)
{
    char was[8];
    int n;
    scene(1360, 800, 0);
    open_it();
    /* one altitude: that alone, and the others stay as they are */
    gw_copy(was, sizeof was, row_at(24000)->now[1]);
    put("FL300", 0, "280");
    CHECK(strcmp(row_at(30000)->text[0], "280") == 0);
    bn_key(NK_KEY_TAB);
    bn_frames(2);
    bn_type("90");
    n = desk_sent();
    bn_key(NK_KEY_ENTER);
    bn_frames(2);
    CHECK(desk_sent() == n + 1 && strcmp(desk_last(), "wind fl300 280/90") == 0);
    CHECK(strcmp(row_at(30000)->text[1], "90") == 0); /* it does not go back while the server has not said it */
    bn_key(NK_KEY_ENTER);
    bn_frames(2);
    CHECK(desk_sent() == n + 1); /* nor is it sent twice */
    bn_wait(1.5);
    CHECK(row_at(30000)->hand && blows(30000, "280", "90") && !row_at(24000)->hand && strcmp(row_at(24000)->now[1], was) == 0);
    CHECK(tab()->menu == MENU_WIND);
    /* the ground, with the keys only: down, up, and Tab to the gusts; a field that is left empty is what stands there grey */
    click_field(T(gui_sweatbox_wind_ground), 1);
    bn_type("30");
    bn_key(NK_KEY_TAB);
    bn_frames(2);
    CHECK(sbw_focused(bn_w) == EDIT_WIND + 2);
    bn_key(NK_KEY_TAB);
    bn_frames(2);
    CHECK(sbw_focused(bn_w) == EDIT_WIND + 3);
    bn_key(NK_KEY_UP);
    bn_frames(2);
    CHECK(sbw_focused(bn_w) == EDIT_WIND);
    bn_key(NK_KEY_DOWN);
    bn_frames(2);
    bn_type("200");
    bn_key(NK_KEY_DOWN);
    bn_frames(2);
    bn_type("210");
    n = desk_sent();
    CHECK(bn_click_on(T(gui_sweatbox_wind_set)));
    bn_frames(2);
    CHECK(desk_sent() == n + 2); /* the ground, and all altitudes at once */
    CHECK(strncmp(desk_line(-2), "wind EIZZ ", 10) == 0 && strcmp(strchr(desk_line(-2), '/'), "/30") == 0);
    CHECK(strncmp(desk_last(), "wind 3000 200/", 14) == 0 && strstr(desk_last(), " 6000 210/") != NULL);
    bn_wait(1.5);
    CHECK(row_at(0)->hand && strcmp(row_at(0)->now[1], "30") == 0 && row_at(0)->now[2][0] == '\0');
    CHECK(row_at(3000)->hand && row_at(6000)->hand && !row_at(9000)->hand);
    CHECK(plain());
    shot("wind-set");
    /* the small cross: the real one again */
    {
        float x, y;
        at_field("FL300", 2, &x, &y);
        n = desk_sent();
        bn_wait(0.5);
        bn_click(x + 31.0f + 6.0f + 9.0f, y);
        bn_frames(2);
        CHECK(desk_sent() == n + 1 && strcmp(desk_last(), "wind fl300 real") == 0);
        bn_wait(1.5);
        CHECK(!row_at(30000)->hand && row_at(30000)->text[0][0] == '\0');
        /* so does an empty row */
        click_field(bn_fill(T(gui_sweatbox_wind_feet), 6000), 0);
        bn_key(NK_KEY_DEL);
        click_field(bn_fill(T(gui_sweatbox_wind_feet), 6000), 1);
        bn_key(NK_KEY_DEL);
        bn_key(NK_KEY_ENTER);
        bn_frames(2);
        CHECK(strcmp(desk_last(), "wind 6000 real") == 0);
        at_field(T(gui_sweatbox_wind_ground), 2, &x, &y);
        bn_wait(1.5);
        bn_click(x + 31.0f + 6.0f + 9.0f, y);
        bn_frames(2);
        CHECK(strcmp(desk_last(), "wind EIZZ real") == 0);
    }
    bn_wait(1.5);
    CHECK(!row_at(0)->hand && !row_at(6000)->hand && row_at(3000)->hand);
    /* gusts: those of the report stand there grey and count, those that were set can be taken away */
    put(T(gui_sweatbox_wind_ground), 0, "90");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.5);
    CHECK(strcmp(desk_last(), "wind EIZZ 090/12g24") == 0 && strcmp(row_at(0)->text[2], "24") == 0);
    n = desk_sent();
    put(T(gui_sweatbox_wind_ground), 0, "90"); /* the same as 090 */
    bn_key(NK_KEY_ENTER);
    bn_frames(2);
    CHECK(desk_sent() == n);
    click_field(T(gui_sweatbox_wind_ground), 2);
    bn_key(NK_KEY_DEL);
    bn_key(NK_KEY_ENTER);
    bn_wait(1.5);
    CHECK(strcmp(desk_last(), "wind EIZZ 090/12") == 0 && row_at(0)->now[2][0] == '\0' && strcmp(tab()->s->wind, "090/12") == 0);
    /* an altitude between the usual ones, set as a command by somebody else, has a row, too */
    CHECK(sbx_sim_command(desk_sim(), 0, "wind fl320 300/100", NULL, NULL) == 0);
    bn_wait(1.5);
    CHECK(tab()->wind.n == 11 && row_at(32000)->hand && blows(32000, "300", "100") && bn_count("FL320") == 1);
    /* speed 0: calm there */
    put("FL320", 1, "0");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.5);
    CHECK(strcmp(desk_last(), "wind fl320 none") == 0 && blows(32000, "", "0"));
    /* everything real, and nothing at all */
    CHECK(bn_click_on(T(gui_sweatbox_wind_real)));
    bn_wait(1.5);
    CHECK(strcmp(desk_last(), "wind real") == 0 && tab()->wind.n == 10 && !row_at(3000)->hand && !blows(30000, "", "0"));
    CHECK(bn_click_on(T(gui_sweatbox_wind_none)));
    bn_wait(1.5);
    CHECK(strcmp(desk_last(), "wind none") == 0 && blows(30000, "", "0") && blows(0, "", "0") && bn_says(T(gui_sweatbox_wind_off)));
    /* now one thing set is that one, and the cross gives the calm back */
    put("FL300", 1, "80");
    bn_key(NK_KEY_ENTER);
    bn_frames(2);
    CHECK(strcmp(desk_last(), "wind none") == 0 && sbw_focused(bn_w) == EDIT_WIND + 7 * 3); /* from where? */
    bn_type("280");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.5);
    CHECK(strcmp(desk_last(), "wind fl300 280/80") == 0 && blows(30000, "280", "80") && blows(24000, "", "0") && blows(34000, "", "0"));
    CHECK(plain());
    bn_close();
}

/* A button of the panel, not what the map has of the same name. */
static void press(const char *z)
{
    bn_text t;
    int i, found = 0;
    for (i = 0; !found && bn_find(z, 1, i, &t); i++)
        found = t.r.x > tab()->menu_at.x && t.r.x < tab()->menu_at.x + 330.0f && t.r.y > 60.0f;
    if (!found)
        printf("no \"%s\" in the panel\n", z);
    CHECK(found);
    bn_click(t.r.x + 3.0f, t.r.y + 5.0f);
    bn_wait(1.5);
}

/* The active runway: by the wind, then one that is chosen, then by the wind again; the same for who only watches, and with an older server. */
static void active_runway(void)
{
    char rw[SBX_NAME_MAX + 1], use[SBX_NAME_MAX + 1], z[40];
    int from, n;
    scene(1360, 800, 0);
    open_it();
    CHECK(strcmp(ctl_wind_at(tab(), "EIZZ"), "280/12G24") == 0);
    ctl_active(tab(), "EIZZ", use);
    CHECK(strncmp(use, "28", 2) == 0 && ctl_in_use(tab(), "EIZZ", &from)[0] != '\0' && from == V2_SBX_RUNWAY_WIND);
    snprintf(z, sizeof z, "%s", bn_fill(T(gui_sweatbox_wind_active_auto_now), use));
    CHECK(bn_says(z) && bn_says(T(gui_sweatbox_wind_active_wind)));
    n = desk_sent();
    press(z); /* it is so already */
    CHECK(desk_sent() == n && tab()->menu == MENU_WIND);
    press("10R");
    CHECK(desk_sent() == n + 1 && strcmp(desk_last(), "active EIZZ 10R") == 0);
    ctl_active(tab(), "EIZZ", rw);
    (void)ctl_in_use(tab(), "EIZZ", &from);
    CHECK(strcmp(rw, "10R") == 0 && from == V2_SBX_RUNWAY_HAND && !bn_says(z));
    CHECK(bn_says(T(gui_sweatbox_wind_active_auto)) && bn_says(T(gui_sweatbox_wind_active_hand)) && plain());
    shot("wind-runway");
    press("10R"); /* it is so already */
    CHECK(desk_sent() == n + 1);
    /* the wind does not change it any more, and the button at the top says it */
    CHECK(sbx_sim_command(desk_sim(), 0, "wind 290/30", NULL, NULL) == 0);
    bn_wait(6.5);
    ctl_active(tab(), "EIZZ", rw);
    CHECK(strcmp(rw, "10R") == 0 && bn_says(bn_fill(T(gui_sweatbox_wind_runway), "10R", "290/30")));
    press(T(gui_sweatbox_wind_active_auto));
    CHECK(desk_sent() == n + 2 && strcmp(desk_last(), "active EIZZ auto") == 0);
    ctl_active(tab(), "EIZZ", rw);
    CHECK(strcmp(rw, use) == 0 && bn_says(z));
    /* who only watches reads which one it is */
    desk_session[0].mine = 0;
    desk_tell();
    bn_wait(1.2);
    CHECK(tab()->menu == MENU_WIND && !bn_says(z) && bn_says(T(gui_sweatbox_wind_active)) && bn_count(use) >= 2 && plain());
    bn_close();
    /* an older server knows of none: the panel is what it was, and the button has the wind alone */
    bn_open(1360, 800, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(12);
    desk_old = 1;
    bn_frames(8);
    desk_fly(1.0);
    desk_weather(0);
    bn_wait(2.2);
    CHECK(ctl_in_use(tab(), "EIZZ", &from)[0] == '\0' && from == 0 && strcmp(button("EIZZ"), "280/12G24") == 0);
    open_it();
    CHECK(!bn_says(T(gui_sweatbox_wind_active)) && bn_sees(T(gui_sweatbox_wind_ground)) && plain());
    bn_close();
}

/* What cannot be is not sent, and its field has another edge; it is still there after a click beside the panel. */
static void wrong(void)
{
    static const struct {
        const char *row;
        int col;
        const char *z;
    } BAD[] = {{"FL300", 0, "361"}, {"FL300", 1, "251"}, {"FL300", 0, "2x"}, {"", 2, "5"}, {"", 1, "100"}, {"", 0, "abc"}};
    size_t i;
    int n;
    scene(1360, 800, 0);
    for (i = 0; i < sizeof BAD / sizeof BAD[0]; i++) {
        open_it();
        n = desk_sent();
        put(BAD[i].row[0] != '\0' ? BAD[i].row : T(gui_sweatbox_wind_ground), BAD[i].col, BAD[i].z);
        if (i == 0)
            shot("wind-wrong");
        bn_key(NK_KEY_ENTER);
        bn_frames(2);
        CHECK(desk_sent() == n);
        CHECK(bn_click_on(T(gui_sweatbox_wind_set)));
        bn_wait(0.6);
        CHECK(desk_sent() == n && bn_says(T(gui_sweatbox_off_wind)));
        bn_chord(GK_ESC, 0);
        bn_frames(3);
    }
    open_it();
    put("FL240", 0, "300");
    bn_click(700.0f, 700.0f);
    bn_frames(3);
    CHECK(tab()->menu == MENU_SHUT);
    n = desk_sent();
    open_it();
    CHECK(strcmp(row_at(24000)->text[0], "300") == 0);
    /* the server says another thing of that row meanwhile: what was typed stays, and the rest is new */
    CHECK(sbx_sim_command(desk_sim(), 0, "wind fl240 100/33", NULL, NULL) == 0);
    bn_wait(1.5);
    CHECK(strcmp(row_at(24000)->text[0], "300") == 0 && strcmp(row_at(24000)->text[1], "33") == 0);
    bn_chord(GK_ESC, 0);
    bn_frames(3);
    open_it();
    CHECK(desk_sent() == n && strcmp(row_at(24000)->text[0], "100") == 0);
    /* refused: what was typed is to be sent again after a moment */
    desk_refuse("wind", "No.");
    put("FL240", 1, "44");
    bn_key(NK_KEY_ENTER);
    bn_wait(4.0);
    CHECK(strcmp(row_at(24000)->text[1], "44") == 0 && row_at(24000)->sent <= 0.0);
    bn_key(NK_KEY_ENTER);
    bn_wait(1.5);
    CHECK(blows(24000, "100", "44"));
    bn_close();
}

/* Why there is none; who only watches; an older server; and many rows in a low window. */
static void in_other_cases(void)
{
    static const struct {
        int lack;
        text_ref says;
    } WHY[] = {{V2_SBX_WIND_NO_SOURCE, TR(gui_sweatbox_wind_no_source)}, {V2_SBX_WIND_COMING, TR(gui_sweatbox_wind_coming)}, {V2_SBX_WIND_LOST, TR(gui_sweatbox_wind_lost)}};
    size_t i;
    int n;
    for (i = 0; i < sizeof WHY / sizeof WHY[0]; i++) {
        scene(900, 560, WHY[i].lack);
        CHECK(bn_sees(T(gui_sweatbox_wind_calm)));
        open_it();
        CHECK(bn_says(text_get(text_lang_now, WHY[i].says)) && blows(0, "", "0") && plain());
        bn_close();
    }
    scene(900, 560, 0);
    for (i = 0; i < 9; i++) {
        char z[40];
        snprintf(z, sizeof z, "wind %d00 270/%d", 100 + 7 * (int)i, 10 + (int)i);
        CHECK(sbx_sim_command(desk_sim(), 0, z, NULL, NULL) == 0);
    }
    bn_wait(1.5);
    open_it();
    CHECK(tab()->wind.n == 19 && bn_find(T(gui_sweatbox_wind_none), 1, 0, NULL) && bn_says(bn_fill(T(gui_sweatbox_wind_ages), 7, 20)));
    CHECK(bn_cut_text() == 0 && bn_dots() == 0);
    CHECK(!bn_find("FL390", 1, 0, NULL));
    bn_key(NK_KEY_UP); /* from the first to the last */
    bn_frames(4);
    CHECK(bn_find("FL390", 1, 0, NULL) && sbw_focused(bn_w) == EDIT_WIND + 18 * 3);
    shot("wind-many");
    click_field(T(gui_sweatbox_wind_ground), 1); /* and not the one that is scrolled under it */
    CHECK(sbw_focused(bn_w) == EDIT_WIND + 1);
    bn_close();

    /* another airport has a wind of its own, and what is set in the panel is set there */
    scene(1360, 800, 0);
    (void)desk_add("EIZA", desk_apt_no(1), 1);
    bn_wait(1.2);
    sbc_look(tab()->c, desk_at_no(1, 0, 0), 4.0);
    bn_wait(1.2);
    CHECK(strcmp(ctl_wind_at(tab(), tab()->s->icao), "280/12G24") == 0);
    CHECK(ctl_wind_at(tab(), "EIZA")[0] != '\0' && strcmp(ctl_wind_at(tab(), "EIZA"), "280/12G24") != 0);
    CHECK(bn_click_on(button("EIZA")));
    bn_frames(3);
    CHECK(tab()->menu == MENU_WIND && strcmp(tab()->wind.icao, "EIZA") == 0 && bn_says(bn_fill(T(gui_sweatbox_wind_only_forecast), 7)));
    put(T(gui_sweatbox_wind_ground), 0, "90");
    put(T(gui_sweatbox_wind_ground), 1, "17");
    n = desk_sent();
    bn_key(NK_KEY_ENTER);
    bn_wait(1.5);
    CHECK(desk_sent() == n + 1 && strcmp(desk_last(), "wind EIZA 090/17") == 0);
    CHECK(strcmp(ctl_wind_at(tab(), "EIZA"), "090/17") == 0 && strcmp(ctl_wind_at(tab(), tab()->s->icao), "280/12G24") == 0);
    shot("wind-second");
    bn_close();

    scene(1360, 800, 0);
    desk_session[0].mine = 0;
    desk_tell();
    bn_wait(1.2);
    open_it();
    n = desk_sent();
    CHECK(sbw_focused(bn_w) != EDIT_WIND && plain());
    CHECK(bn_click_on(T(gui_sweatbox_wind_real)));
    bn_wait(0.6);
    CHECK(desk_sent() == n && bn_says(T(gui_sweatbox_off_watch)));
    bn_close();

    bn_open(1360, 800, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(3);
    desk_session[0].wind_base = 0;
    bn_wait(1.0);
    CHECK(bn_sees("270/12"));
    CHECK(bn_click_on("270/12"));
    bn_frames(3);
    CHECK(tab()->menu == MENU_SHUT); /* only a fact, there is nothing to show */
    bn_close();
}

void the_wind(const char *dir)
{
    shots = dir;
    what_it_shows();
    by_hand();
    active_runway();
    wrong();
    in_other_cases();
}
