/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* That neither editor of the sweatbox window loses work or falls over: a case
 * for each way it once did. SBXUI_ONLY=lost SBXUI_CASE=NAME runs one. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "bench.h"
#include "desk.h"
#include "gui/fetch.h"
#include "gui/input.h"
#include "gui/platform.h"
#include "gui/sbxeds.h"
#include "gui/ui_sbxair.h"
#include "sbxui.h"
#include "sweatbox/geom.h"
#include "sweatbox/native.h"
#include "text/gui.h"

#define HEAD "{\"format\":\"openfsd scenario\",\"version\":1,\"airport\":\"EIDW\",\"aircraft\":[\n"
#define EIN1 "{\"callsign\":\"EIN1\",\"type\":\"A320\",\"at\":{\"position\":[53.42,-6.27]}}"
#define EIN2 "{\"callsign\":\"EIN2\",\"type\":\"A320\",\"at\":{\"position\":[53.42,-6.28]}}"

static const char *shots;
static char dir[400];

static const aed *air(void) { return sbx_air_model(sbw_tab_state(bn_w, SBW_SCENARIO)); }
static const ape *apt(void) { return sbx_apt_model(sbw_tab_state(bn_w, SBW_AIRPORT)); }

static const char *at(const char *name)
{
    static char z[4][600];
    static int i;
    i = (i + 1) % 4;
    snprintf(z[i], sizeof z[i], "%s/%s", dir, name);
    return z[i];
}

static void put(const char *name, const char *text, size_t n)
{
    FILE *f = fopen(at(name), "wb");
    CHECK(f != NULL && fwrite(text, 1, n, f) == n);
    if (f != NULL)
        fclose(f);
}

static void put_z(const char *name, const char *text) { put(name, text, strlen(text)); }

/* What is in a file: "" none. */
static const char *get(const char *name)
{
    static buf b;
    buf_free(&b);
    buf_init(&b, 16u << 20);
    if (gft_read(at(name), 16u << 20, &b) != 0)
        b.len = 0;
    buf_put(&b, "", 1);
    return (const char *)b.p;
}

static void shot(const char *name)
{
    char z[600];
    CHECK(bn_cut_text() == 0);
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/lost-%s.png", shots, name);
    (void)bn_shot(z);
}

/* The copy for a crash is written by a thread, in real time: is it there, within 5 s? */
static int kept_with(const char *name, const char *text)
{
    struct timespec ms = {0, 1000000};
    int i;
    for (i = 0; i < 5000 && strstr(get(name), text) == NULL; i++) {
        (void)nanosleep(&ms, NULL);
        bn_frames(1);
    }
    return strstr(get(name), text) != NULL;
}

static int kept(const char *name) { return kept_with(name, "{"); }

/* The bar: some of the file could not be read. */
static int partly(void) { return bn_says(TN(gui_edit_bar_parts_not_read, 1)) || bn_says(TN(gui_edit_bar_parts_not_read, 2)); }
/* The question before saving over such a file. */
static int asks_partly(void) { return bn_says(TN(gui_edit_over_not_read, 1)) || bn_says(TN(gui_edit_over_not_read, 2)); }
static int not_kept(void)
{
    return bn_says(T(gui_edit_left_not_kept)) || bn_says(T(gui_edit_left_too_large)) || bn_says(T(gui_edit_left_not_writable));
}

static void begin(void) { bn_open(1360, 860, 1.0f, at("sweatbox.conf")); }

static void put_eizz(void)
{
    buf b;
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_airport_write(desk_apt(1), &b) == 0);
    put("EIZZ.airport.json", (const char *)b.p, b.len);
    buf_free(&b);
}

static void open_it(const char *name)
{
    sbw_open(bn_w, at(name));
    bn_wait(0.5);
}

/* The field right of a label in a panel: its text is replaced. */
static void fill(const char *label, const char *text)
{
    bn_text t;
    CHECK(bn_find(label, 1, 0, &t));
    bn_click(t.r.x + 150.0f, t.r.y + 8.0f);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type(text);
}

/* The keyboard into one of a panel's fields that may be out of sight. */
static void into(int id)
{
    edk_focus((edk *)(uintptr_t)sbx_apt_kit(sbw_tab_state(bn_w, SBW_AIRPORT)), id);
    bn_frames(3);
}

/* ---- 1: a frequency's name and number are two fields -------------------------------------- */

static void frequency(void)
{
    const sbx_freq *f;
    char waits[200];
    bn_text t;
    size_t n;
    put_eizz();
    begin();
    open_it("EIZZ.airport.json");
    CHECK(bn_click_on(T(gui_airport_panel_airport)));
    bn_frames(3);
    n = apt()->now.d.nfreq;
    CHECK(n > 0);
    into(70); /* the first one's number */
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("121.7");
    bn_key(NK_KEY_TAB);
    f = &apt()->now.d.freq[0];
    CHECK(f->khz == 121700u && f->name[0] != '\0' && apt()->now.d.nfreq == n);
    into(40);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("Apron");
    bn_key(NK_KEY_TAB);
    f = &apt()->now.d.freq[0];
    CHECK(strcmp(f->name, "Apron") == 0 && f->khz == 121700u);
    /* a new one: its name first, then its number */
    into(96);
    bn_type("Tower");
    bn_key(NK_KEY_TAB);
    CHECK(apt()->now.d.nfreq == n); /* a name is not a frequency yet */
    CHECK(bn_sees("Tower"));
    (void)text_snprintf(waits, sizeof waits, T(gui_airport_why_freq_waits), "Tower");
    CHECK(bn_find(waits, 1, 0, &t));
    shot("freq-1");
    bn_type("118.6");
    bn_key(NK_KEY_TAB);
    CHECK(apt()->now.d.nfreq == n + 1u);
    f = &apt()->now.d.freq[n];
    CHECK(strcmp(f->name, "Tower") == 0 && f->khz == 118600u);
    CHECK(bn_sees("118.600"));
    /* one without a name, and nothing at all */
    CHECK(edk_typing(sbx_apt_kit(sbw_tab_state(bn_w, SBW_AIRPORT)), 96) != NULL); /* the next one can be typed */
    into(97);
    bn_type("128.5");
    bn_key(NK_KEY_ENTER);
    CHECK(apt()->now.d.nfreq == n + 2u && apt()->now.d.freq[n + 1u].khz == 128500u && apt()->now.d.freq[n + 1u].name[0] == '\0');
    into(96);
    bn_key(NK_KEY_TAB);
    bn_key(NK_KEY_TAB);
    CHECK(apt()->now.d.nfreq == n + 2u && apt()->now.d.nfreq < 16u);
    shot("freq-2");
    bn_chord(GK_ESC, 0);
    bn_key(NK_KEY_TEXT_UNDO);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(apt()->now.d.nfreq == n);
    bn_close();
}

/* ---- 2, 3: a file that could not be read whole ---------------------------------------------- */

static const char HALF_APT[] =
    "{\"format\":\"openfsd airport\",\"version\":1,\"icao\":\"EIDW\",\"elevation\":242,\"variation\":\"1.5W\",\n"
    "\"runways\":[{\"ends\":[{\"name\":\"10R\",\"at\":[53.42242,-6.29004]},{\"name\":\"28L\",\"at\":[53.42024,-6.24986]}]},\n"
    "{\"ends\":[{\"name\":\"16\",\"at\":[53.43694,-6.26194]},{\"nam\":\"34\",\"at\":[53.41992,-6.24978]}]}],\n"
    "\"taxiways\":[{\"name\":\"A\",\"lines\":[[[53.424,-6.29],[53.4215,-6.26]]]}]}\n";
static const char HALF_AIR[] = HEAD EIN1 ",\n{\"callsign\":\"EIN12345678\",\"type\":\"A320\",\"at\":{\"position\":[53.42,-6.27]}},\n"
                                         "{\"callsign\":\"RYR2\",\"type\":\"B738\",\"at\":{\"position\":[53.42,-6.28]}}]}\n";

static void change(int tab)
{
    char w[200];
    if (tab == SBW_AIRPORT)
        CHECK(ape_set((ape *)(uintptr_t)apt(), APE_F_NAME, "Dublin", w, sizeof w) == 0);
    else
        CHECK(aed_set((aed *)(uintptr_t)air(), 0, AED_C_TYPE, "B738", w, sizeof w) == 0);
    bn_frames(3);
}

static void half_read(void)
{
    int k;
    for (k = 0; k < 2; k++) {
        const char *name = k ? "x.scenario.json" : "x.airport.json", *other = k ? "y.scenario.json" : "y.airport.json", *was = k ? HALF_AIR : HALF_APT;
        int tab = k ? SBW_SCENARIO : SBW_AIRPORT;
        put_z(name, was);
        begin();
        open_it(name);
        CHECK(sbw_tab_shown(bn_w) == tab);
        CHECK(partly()); /* in the bar, as long as it is so */
        bn_wait(30.0);
        CHECK(partly());
        shot(k ? "half-air-1" : "half-apt-1");
        change(tab);
        bn_chord('S', GK_MOD_CMD);
        bn_wait(0.5);
        CHECK(strcmp(get(name), was) == 0); /* asked first */
        CHECK(asks_partly());
        shot(k ? "half-air-2" : "half-apt-2");
        bn_click_on(T(gui_edit_over_cancel));
        bn_wait(0.5);
        CHECK(strcmp(get(name), was) == 0);
        CHECK(partly());
        /* under another name: the old file stays */
        bn_chord('S', GK_MOD_CMD);
        bn_wait(0.3);
        bn_click_on(T(gui_edit_over_save_as));
        bn_wait(0.5);
        bn_key(NK_KEY_TEXT_SELECT_ALL);
        bn_type(other);
        bn_key(NK_KEY_ENTER);
        bn_wait(0.5);
        CHECK(strcmp(get(name), was) == 0);
        CHECK(strlen(get(other)) > 100u);
        CHECK(!partly()); /* that one is whole */
        CHECK(!(k ? aed_dirty(air()) : ape_dirty(apt())));
        bn_close();
        /* over it, when that is wanted; and only one question */
        begin();
        open_it(name);
        change(tab);
        bn_chord('S', GK_MOD_CMD);
        bn_wait(0.3);
        bn_click_on(T(gui_edit_over_anyway));
        bn_wait(0.5);
        CHECK(strcmp(get(name), was) != 0 && strlen(get(name)) > 100u);
        CHECK(!partly());
        if (k)
            CHECK(aed_set((aed *)(uintptr_t)air(), 0, AED_C_TYPE, "A321", (char[200]){0}, 200) == 0);
        else
            CHECK(ape_set((ape *)(uintptr_t)apt(), APE_F_NAME, "Dublin 2", (char[200]){0}, 200) == 0);
        bn_frames(2);
        bn_chord('S', GK_MOD_CMD);
        bn_wait(0.3);
        CHECK(strstr(get(name), k ? "A321" : "Dublin 2") != NULL);
        bn_close();
        /* closing the window: "Save" asks the same, and Cancel there keeps the window */
        put_z(name, was);
        begin();
        open_it(name);
        change(tab);
        sbw_close(bn_w);
        bn_wait(0.3);
        bn_click_on(T(gui_sweatbox_closing_save));
        bn_wait(0.3);
        CHECK(asks_partly() && !sbw_closed(bn_w));
        bn_click_on(T(gui_edit_over_cancel));
        bn_wait(0.3);
        CHECK(!sbw_closed(bn_w) && strcmp(get(name), was) == 0);
        sbw_close(bn_w);
        bn_wait(0.3);
        bn_click_on(T(gui_sweatbox_closing_save));
        bn_wait(0.3);
        bn_click_on(T(gui_edit_over_anyway));
        bn_wait(0.3);
        CHECK(sbw_closed(bn_w) && strcmp(get(name), was) != 0);
        bn_close();
    }
}

/* ---- 4: text that is still being typed ---------------------------------------------------------- */

static void type_title(void)
{
    CHECK(bn_click_on("Scenario"));
    bn_frames(3);
    fill(T(gui_scenario_file_name), "Just typed");
}

static void typed(void)
{
    int k;
    for (k = 0; k < 5; k++) {
        put_z("s.scenario.json", "{\"format\":\"openfsd scenario\",\"version\":1,\"title\":\"One\",\"airport\":\"EIDW\",\"aircraft\":[\n" EIN1 "]}\n");
        begin();
        open_it("s.scenario.json");
        type_title();
        CHECK(!aed_dirty(air()));
        switch (k) {
        case 0: /* closed, and saved by the question */
        case 1: /* the same from another tab */
            if (k == 1) {
                bn_chord('1', GK_MOD_CMD);
                bn_wait(0.3);
                CHECK(strcmp(air()->head.title, "Just typed") == 0);
            }
            sbw_close(bn_w);
            bn_wait(0.3);
            CHECK(!sbw_closed(bn_w));
            bn_click_on(T(gui_sweatbox_closing_save));
            bn_wait(0.3);
            CHECK(sbw_closed(bn_w));
            CHECK(strstr(get("s.scenario.json"), "Just typed") != NULL);
            bn_close();
            break;
        case 2: /* a crash while it is typed: the bench goes without closing */
        case 3: /* ... with a text that is refused */
            if (k == 3) {
                CHECK(bn_click_on("EIN1"));
                bn_wait(0.6);
                bn_key(NK_KEY_ENTER);
                bn_type("EIN 1?"); /* no callsign */
            }
            bn_wait(8.0);
            CHECK(kept_with("scenario-1.autosave", k == 3 ? "EIN 1?" : "Just typed"));
            put_z("kept", get("scenario-1.autosave"));
            bn_close();
            CHECK(rename(at("kept"), at("scenario-1.autosave")) == 0);
            begin();
            sbw_go(bn_w, SBW_SCENARIO);
            bn_wait(0.5);
            bn_click_on(T(gui_edit_left_back));
            bn_wait(0.5);
            CHECK(strcmp(air()->head.title, "Just typed") == 0);
            CHECK(aed_dirty(air()));
            if (k == 3) {
                CHECK(bn_sees("EIN 1?")); /* red, where it was typed */
                shot("typed-back");
            }
            bn_close();
            (void)remove(at("scenario-1.autosave"));
            break;
        default: /* a refused text is unsaved work as well */
            bn_key(NK_KEY_ENTER);
            CHECK(bn_click_on("EIN1"));
            bn_wait(0.6);
            bn_key(NK_KEY_ENTER);
            bn_type("EIN 1?");
            bn_chord('S', GK_MOD_CMD);
            bn_wait(0.3);
            CHECK(!aed_dirty(air()));
            sbw_close(bn_w);
            bn_wait(0.3);
            CHECK(!sbw_closed(bn_w));
            shot("typed-refused");
            bn_click_on(T(gui_sweatbox_closing_save));
            bn_wait(0.3);
            CHECK(!sbw_closed(bn_w)); /* it is not in the file, so the window stays and says so */
            CHECK(bn_sees("EIN 1?"));
            sbw_close(bn_w);
            bn_wait(0.3);
            bn_click_on(T(gui_sweatbox_closing_discard));
            bn_wait(0.3);
            CHECK(sbw_closed(bn_w));
            bn_close();
            break;
        }
    }
}

/* ---- 5: another program changed the file ------------------------------------------------------------- */

static void meanwhile(void)
{
    static const char OTHERS[] = HEAD EIN1 ",\n" EIN2 "]}\n";
    put_z("s.scenario.json", HEAD EIN1 "]}\n");
    begin();
    open_it("s.scenario.json");
    change(SBW_SCENARIO);
    bn_chord('S', GK_MOD_CMD); /* nothing has happened: no question */
    bn_wait(0.3);
    CHECK(strstr(get("s.scenario.json"), "B738") != NULL && !aed_dirty(air()));
    CHECK(aed_set((aed *)(uintptr_t)air(), 0, AED_C_TYPE, "A321", (char[200]){0}, 200) == 0);
    put_z("s.scenario.json", OTHERS);
    bn_chord('S', GK_MOD_CMD);
    bn_wait(0.3);
    CHECK(strcmp(get("s.scenario.json"), OTHERS) == 0);
    CHECK(bn_says(T(gui_edit_over_other_program)));
    shot("meanwhile");
    bn_click_on(T(gui_edit_over_cancel));
    bn_wait(0.3);
    CHECK(strcmp(get("s.scenario.json"), OTHERS) == 0 && aed_dirty(air()));
    bn_chord('S', GK_MOD_CMD);
    bn_wait(0.3);
    bn_click_on(T(gui_edit_over_over));
    bn_wait(0.3);
    CHECK(strstr(get("s.scenario.json"), "A321") != NULL && !aed_dirty(air()));
    /* it is gone: saving makes it again */
    CHECK(aed_set((aed *)(uintptr_t)air(), 0, AED_C_TYPE, "A20N", (char[200]){0}, 200) == 0);
    CHECK(remove(at("s.scenario.json")) == 0);
    bn_chord('S', GK_MOD_CMD);
    bn_wait(0.3);
    CHECK(strstr(get("s.scenario.json"), "A20N") != NULL);
    bn_close();
}

/* ---- 6: Tab from a refused field --------------------------------------------------------------------- */

static void refused_tab(void)
{
    put_z("s.scenario.json", HEAD "{\"callsign\":\"EIN1\",\"type\":\"A320\",\"at\":{\"position\":[53.42,-6.27]},\"do\":[\"taxi a b 28l\"]}]}\n");
    begin();
    open_it("s.scenario.json");
    CHECK(bn_click_on("EIN1"));
    bn_wait(0.6);
    fill(T(gui_scenario_one_after), "soon");
    bn_key(NK_KEY_TAB);
    bn_frames(3);
    CHECK(air()->d.e[0].ac.ncmd == 1 && strcmp(air()->d.e[0].ac.cmd[0], "taxi a b 28l") == 0);
    CHECK(bn_sees("taxi a b 28l"));
    CHECK(bn_sees("soon"));
    shot("refused-tab");
    bn_key(NK_KEY_TAB);
    bn_key(NK_KEY_TAB);
    CHECK(strcmp(air()->d.e[0].ac.cmd[0], "taxi a b 28l") == 0);
    bn_close();
}

/* ---- 17: work that a crash left -------------------------------------------------------------------------- */

static void left(void)
{
    char was[4096];
    put_z("s.scenario.json", HEAD EIN1 "]}\n");
    begin();
    CHECK(!bn_sees(T(gui_sweatbox_left_scenario)) && !bn_sees(T(gui_edit_left_back)));
    open_it("s.scenario.json");
    change(SBW_SCENARIO);
    sbw_go(bn_w, SBW_CONTROL);
    bn_wait(8.0);
    CHECK(kept_with("scenario-1.autosave", "B738"));
    snprintf(was, sizeof was, "%s", get("scenario-1.autosave"));
    bn_close(); /* not closed by its user: the copy stays */
    CHECK(strstr(get("scenario-1.autosave"), "B738") != NULL);
    begin();
    CHECK(sbw_tab_shown(bn_w) == SBW_CONTROL);
    bn_wait(0.2);
    CHECK(bn_sees(T(gui_sweatbox_left_scenario)));
    shot("left-1");
    sbw_go(bn_w, SBW_SCENARIO);
    bn_wait(0.2);
    bn_click_on(T(gui_edit_left_back));
    bn_frames(1); /* the power goes again, at once: it is still somewhere */
    CHECK(strstr(get("scenario-1.autosave"), "B738") != NULL);
    CHECK(strstr(get("scenario-1.left1"), "B738") == NULL); /* and only once */
    bn_wait(0.5);
    CHECK(aed_dirty(air()) && !bn_sees(T(gui_edit_left_back)));
    /* the file it is from changed meanwhile: that is still known */
    put_z("s.scenario.json", HEAD EIN2 "]}\n");
    bn_chord('S', GK_MOD_CMD);
    bn_wait(0.3);
    CHECK(bn_says(T(gui_edit_over_other_program)));
    bn_click_on(T(gui_edit_over_over));
    bn_wait(0.3);
    CHECK(strstr(get("s.scenario.json"), "B738") != NULL);
    CHECK(get("scenario-1.autosave")[0] == '\0');
    bn_close();
}

/* ---- 14, and a file that someone else changed on the server ----------------------------------------------- */

#define SHELF(title_) "{\"format\":\"openfsd scenario\",\"version\":1,\"title\":\"" title_ "\",\"airport\":\"EIZZ\",\"aircraft\":[\n" EIN1 "]}\n"

static void online(void)
{
    begin();
    desk_reset();
    desk_scene(1);
    desk_files = 0;
    desk_shelve(V2_SBX_F_SCENARIO, "mike", SHELF("Mike"), strlen(SHELF("Mike")));
    desk_shelve(V2_SBX_F_SCENARIO, "zulu", SHELF("Zulu"), strlen(SHELF("Zulu")));
    bn_net(SBW_ONLINE, "");
    bn_wait(0.5);
    sbw_go(bn_w, SBW_SCENARIO);
    bn_wait(0.3);
}

static void library(void)
{
    size_t n;
    bn_text t;
    int i;
    online();
    CHECK(bn_click_on(T(gui_edit_bar_file)));
    bn_frames(3);
    CHECK(bn_click_on(T(gui_edit_menu_open_server)));
    bn_frames(3);
    CHECK(bn_find("mike", 1, 0, &t));
    bn_move(t.r.x + 5.0f, t.r.y + 5.0f);
    desk_shelve(V2_SBX_F_SCENARIO, "alpha", SHELF("Alpha"), strlen(SHELF("Alpha"))); /* it moves the others down */
    desk_tell();
    bn_wait(0.5);
    CHECK(bn_find("mike", 1, 0, &t));
    bn_click(t.r.x + 5.0f, t.r.y + 5.0f);
    bn_wait(1.0);
    CHECK(strcmp(air()->head.title, "Mike") == 0);
    /* saved twice: what we did ourselves is no reason to ask */
    for (i = 0; i < 2; i++) {
        CHECK(aed_set((aed *)(uintptr_t)air(), 0, AED_C_TYPE, i ? "B738" : "A321", (char[200]){0}, 200) == 0);
        bn_frames(2);
        bn_chord('S', GK_MOD_CMD);
        bn_wait(1.0);
        CHECK(!aed_dirty(air()) && !bn_sees(T(gui_edit_over_cancel)));
        CHECK(strstr(desk_shelf(V2_SBX_F_SCENARIO, "mike", &n), i ? "B738" : "A321") != NULL);
    }
    /* someone else saves it */
    desk_shelve(V2_SBX_F_SCENARIO, "mike", SHELF("Theirs"), strlen(SHELF("Theirs")));
    desk_tell();
    bn_wait(0.5);
    CHECK(aed_set((aed *)(uintptr_t)air(), 0, AED_C_TYPE, "A20N", (char[200]){0}, 200) == 0);
    bn_chord('S', GK_MOD_CMD);
    bn_wait(1.0);
    CHECK(strstr(desk_shelf(V2_SBX_F_SCENARIO, "mike", &n), "Theirs") != NULL);
    CHECK(bn_says(T(gui_edit_over_on_server)));
    shot("library");
    bn_click_on(T(gui_edit_over_over));
    bn_wait(1.0);
    CHECK(strstr(desk_shelf(V2_SBX_F_SCENARIO, "mike", &n), "A20N") != NULL && !aed_dirty(air()));
    bn_close();
}

/* An answer that never comes, as there were too many other lines: nothing is said to be saved. */
static void no_answer(void)
{
    size_t n;
    online();
    CHECK(bn_click_on(T(gui_scenario_begin_new_button)));
    bn_wait(0.3);
    CHECK(bn_click_on(T(gui_scenario_new)));
    bn_wait(0.6);
    CHECK(bn_click_on(T(gui_scenario_tab_scenario))); /* the panel's */
    bn_wait(0.6);
    desk_flood = 1100;
    CHECK(bn_click_on(T(gui_edit_server_save)));
    bn_wait(1.0);
    shot("no-answer");
    CHECK(desk_flood == 0 && desk_shelf(V2_SBX_F_SCENARIO, "EIZZ", &n) != NULL);
    CHECK(bn_says(T(gui_edit_server_save_no_answer)) && !bn_says(T(gui_edit_server_saved)) && aed_dirty(air()));
    CHECK(bn_click_on(T(gui_edit_server_save))); /* nothing hangs; and as it was there, it asks */
    bn_wait(0.6);
    shot("no-answer-2");
    CHECK(bn_click_on(T(gui_edit_server_replace)));
    bn_wait(1.0);
    CHECK(bn_says(T(gui_edit_server_saved)) && !aed_dirty(air()));
    /* the same with a file that is asked for */
    CHECK(bn_click_on(T(gui_edit_bar_file)));
    bn_frames(3);
    CHECK(bn_click_on(T(gui_edit_menu_open_server)));
    bn_frames(3);
    CHECK(bn_click_on("zulu"));
    bn_wait(1.0);
    CHECK(strcmp(air()->head.title, "Zulu") == 0);
    bn_close();
}

/* ---- 13, 15 and recent files: the file dialog ------------------------------------------------------------ */

static void dialog(void)
{
    static const char OTHER[] = "{\"format\":\"openfsd scenario\",\"version\":1,\"title\":\"My tower\",\"airport\":\"EIDW\",\"aircraft\":[" EIN1 "]}\n";
    bn_text t;
    put_z("my-tower.scenario.json", OTHER);
    put_z("tower.scenario.json", SHELF("Tower"));
    put_z("tower 2.scenario.json", SHELF("Tower 2"));
    put_z("broken.scenario.json", "{\"format\":\"openfsd scenario\",\"version\":1,\"aircraft\":[");
    put_z("words.scenario.json", "nothing of the kind");
    begin();
    sbw_go(bn_w, SBW_SCENARIO);
    bn_frames(3);
    bn_chord('O', GK_MOD_CMD);
    bn_wait(0.4);
    bn_type("tower.scenario.json");
    bn_frames(2);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.4);
    CHECK(strcmp(air()->head.title, "Tower") == 0);
    bn_chord('O', GK_MOD_CMD);
    bn_wait(0.4);
    if (bn_find("lost", 0, 0, &t)) {} /* the directory is the one of the last file */
    bn_type("tower 2"); /* the beginning of one name, in the middle of none */
    bn_key(NK_KEY_ENTER);
    bn_wait(0.4);
    CHECK(strcmp(air()->head.title, "Tower 2") == 0);
    bn_chord('O', GK_MOD_CMD);
    bn_wait(0.4);
    bn_type("TOWER"); /* the shorter name is the nearer one */
    bn_key(NK_KEY_ENTER);
    bn_wait(0.4);
    CHECK(strcmp(air()->head.title, "Tower") == 0);
    /* another order while a file is chosen: it stays chosen */
    bn_chord('O', GK_MOD_CMD);
    bn_wait(0.4);
    CHECK(bn_click_on("my-tower.scenario.json"));
    bn_wait(0.6);
    CHECK(bn_click_on(T(gui_files_by_time)));
    bn_wait(0.6);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.4);
    CHECK(strcmp(air()->head.title, "My tower") == 0);
    /* what is no scenario does not stay among the recent files */
    sbw_open(bn_w, at("broken.scenario.json"));
    bn_wait(0.4);
    sbw_open(bn_w, at("words.scenario.json"));
    bn_wait(3.0);
    CHECK(strstr(get("sweatbox.conf"), "tower.scenario.json") != NULL);
    CHECK(strstr(get("sweatbox.conf"), "broken") == NULL && strstr(get("sweatbox.conf"), "words") == NULL);
    bn_close();
}

/* ---- 19: menus and the tabs ------------------------------------------------------------------------------- */

static void menu_and_tabs(void)
{
    begin();
    sbw_go(bn_w, SBW_SCENARIO);
    bn_frames(3);
    CHECK(bn_click_on(T(gui_edit_bar_file)));
    bn_frames(3);
    CHECK(bn_sees(T(gui_edit_menu_open_server)));
    bn_chord('3', GK_MOD_CMD);
    bn_wait(0.3);
    CHECK(sbw_tab_shown(bn_w) == SBW_AIRPORT && !bn_sees(T(gui_edit_menu_open_server)));
    bn_chord('2', GK_MOD_CMD);
    bn_wait(0.3);
    CHECK(sbw_tab_shown(bn_w) == SBW_SCENARIO && !bn_sees(T(gui_edit_menu_open_server)));
    bn_close();
}

/* ---- 9: places and heights ---------------------------------------------------------------------------------- */

static void figures(void)
{
    static const struct {
        int id;
        const char *text, *says; /* NULL: it is taken */
        double a, b;
    } T[] = {{AF_POS, "53.4 -6.2", NULL, 53.4, -6.2},
             {AF_POS, "53,42 -6,27", "point", 0, 0},
             {AF_POS, "53,42, -6,27", "point", 0, 0},
             {AF_POS, "53.42, -6.27", NULL, 53.42, -6.27},
             {AF_POS, "53.42 -6.27 300", "53.42 -6.27", 0, 0},
             {AF_ALT, "3000", NULL, 3000, 0},
             {AF_ALT, "3.000", "3000", 0, 0},
             {AF_ALT, "3,500", NULL, 3500, 0},
             {AF_ALT, "-100", "", 0, 0},
             {AF_ALT, "FL50", NULL, 5000, 0},
             {AF_ALT, "2500", NULL, 2500, 0}};
    size_t i;
    double alt = 0.0;
    sbx_pt pos;
    memset(&pos, 0, sizeof pos);
    put_eizz();
    put_z("s.scenario.json", "{\"format\":\"openfsd scenario\",\"version\":1,\"airport\":\"EIZZ\",\"aircraft\":[{\"callsign\":\"EIN1\",\"type\":\"A320\","
                             "\"at\":{\"position\":[53.4181,-6.2797],\"altitude\":3000,\"speed\":200,\"heading\":90}}]}\n");
    begin();
    open_it("s.scenario.json");
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        edk *k = (edk *)(uintptr_t)sbx_air_kit(sbw_tab_state(bn_w, SBW_SCENARIO));
        const sbx_acdef *d = aed_aircraft(air(), 0);
        pos = d->pos;
        alt = d->alt_ft;
        edk_focus(k, T[i].id);
        bn_frames(3);
        bn_key(NK_KEY_TEXT_SELECT_ALL);
        bn_type(T[i].text);
        bn_key(NK_KEY_ENTER);
        d = aed_aircraft(air(), 0);
        if (T[i].says != NULL) {
            int as_before = fabs(d->pos.lat - pos.lat) < 1e-9 && fabs(d->pos.lon - pos.lon) < 1e-9 && fabs(d->alt_ft - alt) < 1e-9;
            if (!as_before || edk_typing(k, T[i].id) == NULL)
                printf("taken all the same: %s\n", T[i].text);
            CHECK(as_before && edk_typing(k, T[i].id) != NULL && bn_sees(T[i].says));
            if (i == 1 || i == 6)
                shot(i == 1 ? "figures-pos" : "figures-alt");
        } else if (T[i].id == AF_POS)
            CHECK(fabs(d->pos.lat - T[i].a) < 1e-6 && fabs(d->pos.lon - T[i].b) < 1e-6);
        else
            CHECK(fabs(d->alt_ft - T[i].a) < 0.5);
        bn_chord(GK_ESC, 0);
    }
    /* emptied: nobody gave a height, and it is not 0 that stands there then */
    {
        edk *k = (edk *)(uintptr_t)sbx_air_kit(sbw_tab_state(bn_w, SBW_SCENARIO));
        edk_focus(k, AF_ALT);
        bn_frames(3);
        bn_key(NK_KEY_TEXT_SELECT_ALL);
        bn_key(NK_KEY_DEL);
        bn_key(NK_KEY_ENTER);
        bn_frames(3);
        shot("figures-open");
        CHECK(bn_sees(T(gui_scenario_place_ground)) && sbx_acdef_unsaid(aed_aircraft(air(), 0), SBX_AC_UNSAID_ALT));
        CHECK(edk_typing(k, AF_ALT) == NULL || edk_typing(k, AF_ALT)[0] == '\0');
    }
    bn_close();
}

/* ---- 10: first commands that are longer than a cell --------------------------------------------------------- */

static void long_list(void)
{
    static char text[16 * 220 + 600], line[200];
    int i;
    size_t n;
    snprintf(text, sizeof text, "%s{\"callsign\":\"EIN1\",\"type\":\"A320\",\"at\":{\"position\":[53.42,-6.27]},\"do\":[", HEAD);
    for (i = 0; i < 12; i++) {
        n = strlen(text);
        memset(line, 'a' + i, 100);
        line[100] = '\0';
        snprintf(text + n, sizeof text - n, "%s\"say %s\"", i ? "," : "", line);
    }
    n = strlen(text);
    snprintf(text + n, sizeof text - n, "]},\n%s,\n{\"callsign\":\"EIN3\",\"type\":\"A320\",\"at\":{\"position\":[53.42,-6.29]}}]}\n", EIN2);
    put_z("s.scenario.json", text);
    begin();
    open_it("s.scenario.json");
    CHECK(air()->d.e[0].ac.ncmd == 12);
    /* filled down: every one of them, whole */
    aed_go((aed *)(uintptr_t)air(), 0, (int)AED_C_DO, 0);
    aed_go((aed *)(uintptr_t)air(), 2, (int)AED_C_DO, 1);
    bn_frames(3);
    bn_chord('D', GK_MOD_CMD);
    bn_wait(0.3);
    for (i = 1; i < 3; i++) {
        CHECK(air()->d.e[i].ac.ncmd == 12);
        CHECK(air()->d.e[i].ac.ncmd == 12 && strcmp(air()->d.e[i].ac.cmd[11], air()->d.e[0].ac.cmd[11]) == 0);
    }
    /* and in the cell they are not cut by opening and leaving it */
    aed_go((aed *)(uintptr_t)air(), 0, (int)AED_C_DO, 0);
    bn_frames(3);
    bn_key(NK_KEY_ENTER);
    bn_frames(3);
    shot("long-list");
    bn_type("x");
    bn_key(NK_KEY_ENTER);
    bn_frames(3);
    CHECK(air()->d.e[0].ac.ncmd == 12 && strlen(air()->d.e[0].ac.cmd[11]) == 104u);
    bn_close();
}

/* ---- 8: more than a file can have ------------------------------------------------------------------------------ */

static void large(void)
{
    char *text = malloc(4000u * 200u);
    size_t n = 0;
    int i;
    CHECK(text != NULL);
    for (i = 0; i < 4000; i++)
        n += (size_t)snprintf(text + n, 200, "EIN%04d:A320:J:I:EIDW:EGLL:24000:NUGRA1A NUGRA L10 HON UL9 STRUMBLE UN14 VAPID M17 VATRY DCT INKUR Q38 DOLOP:/V/ student one:2000:S:"
                                             "53.%05d:-6.26762:242:0:357\r\n", i, 42000 + i);
    put_z("big.air", text);
    free(text);
    begin();
    open_it("big.air");
    CHECK(aed_count(air()) == 4000);
    change(SBW_SCENARIO);
    bn_wait(8.0);
    CHECK(kept("scenario-1.autosave") && !not_kept());
    bn_chord('S', GK_MOD_CMD);
    bn_wait(0.5);
    bn_key(NK_KEY_ENTER); /* the name beside the old one */
    bn_wait(0.5);
    CHECK(bn_says(T(gui_edit_save_not_saved_large_scenario)) && !bn_says(T(gui_edit_save_not_saved_large_airport)));
    CHECK(aed_dirty(air()) && !plat_exists(at("big.scenario.json"), NULL));
    shot("large");
    bn_close(); /* a crash */
    begin();
    sbw_go(bn_w, SBW_SCENARIO);
    bn_wait(0.2);
    CHECK(bn_click_on(T(gui_edit_left_back)));
    bn_wait(0.5);
    CHECK(aed_count(air()) == 4000 && strcmp(aed_aircraft(air(), 0)->type, "B738") == 0 && strcmp(aed_aircraft(air(), 3999)->callsign, "EIN3999") == 0);
    bn_close();
}

/* An airport can have only so many points and places where they meet. What would be more is refused where it is done, so
 * that everything in the window can be saved, and is kept for a crash. */
static void too_much(void)
{
    static char file[200000];
    gm_str z;
    int i, k, told = 0;
    size_t ways;
    buf b;
    sbx_apt back;
    gm_str_init(&z, file, sizeof file);
    gm_str_puts(&z, "{\"format\":\"openfsd airport\",\"version\":1,\"icao\":\"EIDW\",\"elevation\":242,\"taxiways\":[");
    for (i = 0; i < 60; i++) { /* a comb of 60 lines */
        char q[60];
        gm_str_puts(&z, i ? "," : "");
        snprintf(q, sizeof q, "{\"name\":\"%c%d\",\"lines\":[[", 'A' + i / 20, i % 20 + 1);
        gm_str_puts(&z, q);
        for (k = 0; k < 20; k++) {
            snprintf(q, sizeof q, "%s[%.5f,%.5f]", k ? "," : "", 53.40 + 0.001 * i, -6.30 + 0.003 * k + (k % 2 ? 0.0004 : 0.0));
            gm_str_puts(&z, q);
        }
        gm_str_puts(&z, "]]}");
    }
    gm_str_puts(&z, "]}\n");
    put_z("comb.airport.json", file);
    begin();
    sbw_go(bn_w, SBW_AIRPORT);
    open_it("comb.airport.json");
    CHECK(sbx_way_points(&apt()->now.d) == 1200);
    bn_wait(0.3);
    for (i = 0; i < 12 && !told; i++) {
        bn_key(NK_KEY_TEXT_SELECT_ALL);
        ways = sbx_way_points(&apt()->now.d);
        bn_chord('D', GK_MOD_CMD);
        bn_frames(2);
        told = bn_says(T(gui_airport_too_many_joins));
        CHECK(told == (sbx_way_points(&apt()->now.d) == ways));
        CHECK(sbx_way_points(&apt()->now.d) <= SBX_APT_MAX_WAY_POINTS);
        buf_init(&b, SBX_COPY_MAX);
        CHECK(sbx_airport_write(&apt()->now.d, &b) == 0 && sbx_airport_read(buf_slice(&b), &back, NULL, NULL) == 0);
        sbx_apt_free(&back);
        buf_free(&b);
    }
    CHECK(told);
    shot("too-much");
    bn_wait(8.0);
    CHECK(kept("airport-1.autosave") && !not_kept());
    ways = apt()->now.d.ns;
    bn_close(); /* a crash */
    begin();
    sbw_go(bn_w, SBW_AIRPORT);
    bn_wait(0.2);
    CHECK(bn_click_on(T(gui_edit_left_back)));
    bn_wait(0.5);
    CHECK(apt()->now.d.ns == ways);
    bn_close();
}

/* A copy that cannot be written is told once, and when it can be again the work is kept. A folder is in its way:
 * unlike a folder without the right to write, that stops root as well. */
static void disk(void)
{
    int i, told = 0;
    put_z("e.air", "EIN1:A320:J:I:EIDW:EGLL:24000:DCT:/v/:2000:S:53.42000:-6.26762:242:0:357\r\n");
    begin();
    open_it("e.air");
    change(SBW_SCENARIO);
    bn_wait(8.0);
    CHECK(kept("scenario-1.autosave"));
    CHECK(remove(at("scenario-1.autosave")) == 0 && mkdir(at("scenario-1.autosave"), 0700) == 0);
    put_z("scenario-1.autosave/full", "x");
    bn_key(NK_KEY_TEXT_UNDO);
    change(SBW_SCENARIO);
    for (i = 0; i < 3000 && !told; i++) {
        struct timespec ms = {0, 1000000};
        (void)nanosleep(&ms, NULL);
        bn_frames(1);
        told = bn_says(T(gui_edit_left_not_writable));
    }
    CHECK(told);
    CHECK(remove(at("scenario-1.autosave/full")) == 0 && remove(at("scenario-1.autosave")) == 0);
    bn_key(NK_KEY_TEXT_UNDO);
    change(SBW_SCENARIO);
    bn_wait(8.0);
    CHECK(kept("scenario-1.autosave"));
    bn_close();
}

/* ---- 19: a long text goes on in the next line ---------------------------------------------------------------- */

static void long_lines(void)
{
    static const char ROUTE[] = "NEVRI UL975 LIFFY UL9 KONAN UL607 SPI T180 TOLGI UZ24 NOSPA L984 SULUS Z650 VEMUT DCT RIMET T170 EMPAX";
    static char file[1200];
    const char *q;
    bn_text t;
    int i;
    snprintf(file, sizeof file, "%s{\"callsign\":\"EIN1\",\"type\":\"A320\",\"at\":{\"position\":[53.42,-6.27]},\"plan\":{\"rules\":\"IFR\",\"route\":\"%s\"}}]}\n", HEAD, ROUTE);
    put_z("s.scenario.json", file);
    begin();
    open_it("s.scenario.json");
    bn_wait(0.3);
    CHECK(strcmp(aed_aircraft(air(), 0)->route, ROUTE) == 0);
    /* seen without a click: the second line has what the first one has no room for */
    shot("long-lines");
    CHECK(bn_sees("Z650\xe2\x80\xa6"));
    CHECK(bn_find("T180", 0, bn_find("T180", 0, 1, NULL) ? 1 : 0, &t) && t.r.x > 1040.0f && t.r.x + t.r.w < 1346.0f);
    /* changed in the middle, and the breaks are not in it */
    edk_focus((edk *)(uintptr_t)sbx_air_kit(sbw_tab_state(bn_w, SBW_SCENARIO)), AF_ONE + (int)AED_C_ROUTE);
    bn_frames(3);
    bn_key(NK_KEY_TEXT_END);
    bn_type(" GOLEN DCT DIPSO");
    bn_frames(2);
    shot("long-lines-2");
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_key(NK_KEY_COPY);
    CHECK(strncmp(bn_clip(), ROUTE, sizeof ROUTE - 1u) == 0 && strcmp(bn_clip() + sizeof ROUTE - 1u, " GOLEN DCT DIPSO") == 0);
    bn_key(NK_KEY_TEXT_START);
    bn_type("DCT ");
    for (i = 0; i < 20; i++)
        bn_key(NK_KEY_RIGHT);
    bn_type("X");
    bn_key(NK_KEY_BACKSPACE);
    bn_key(NK_KEY_TAB);
    bn_frames(3);
    q = aed_aircraft(air(), 0)->route;
    CHECK(strncmp(q, "DCT ", 4) == 0 && strncmp(q + 4, ROUTE, sizeof ROUTE - 1u) == 0 && strcmp(q + 4 + sizeof ROUTE - 1u, " GOLEN DCT DIPSO") == 0);
    bn_close();
}

/* The briefing has lines of its own: those stay, and only those. */
static void briefing(void)
{
    static const char TEXT[] = "The evening rush, with the crossing runway in use until 18:00.\n\nTwo of them ask for a direct route.";
    put_z("s.scenario.json", HEAD EIN1 "]}\n");
    begin();
    open_it("s.scenario.json");
    bn_wait(0.3);
    CHECK(bn_click_on("Scenario"));
    bn_wait(0.6);
    edk_focus((edk *)(uintptr_t)sbx_air_kit(sbw_tab_state(bn_w, SBW_SCENARIO)), AF_BRIEF);
    bn_frames(3);
    bn_type("The evening rush, with the crossing runway in use until 18:00.");
    bn_key(NK_KEY_ENTER);
    bn_key(NK_KEY_ENTER);
    bn_type("Two of them ask for a direct route.");
    bn_frames(3);
    shot("briefing");
    bn_chord('S', GK_MOD_CMD);
    bn_wait(0.3);
    CHECK(air()->head.briefing != NULL && strcmp(air()->head.briefing, TEXT) == 0);
    bn_close();
}

/* ---- 7: many rows ----------------------------------------------------------------------------------------------- */

static void many_rows(void)
{
    static char *text;
    size_t n = 0, cap = 4000u * 130u + 200u;
    unsigned i;
    clock_t t0;
    double took;
    text = malloc(cap);
    CHECK(text != NULL);
    n += (size_t)snprintf(text, cap, "%s", HEAD);
    for (i = 0; i < 2000u; i++)
        n += (size_t)snprintf(text + n, cap - n, "%s{\"callsign\":\"T%u\",\"type\":\"A320\",\"at\":{\"position\":[53.42,-6.27]}}", i ? ",\n" : "", i + 1u);
    (void)snprintf(text + n, cap - n, "]}\n");
    put_z("s.scenario.json", text);
    free(text);
    begin();
    open_it("s.scenario.json");
    CHECK(aed_count(air()) == 2000);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_key(NK_KEY_COPY);
    t0 = clock();
    bn_key(NK_KEY_PASTE);
    took = (double)(clock() - t0) / CLOCKS_PER_SEC;
    printf("2,000 rows pasted in %.2f s\n", took);
    CHECK(aed_count(air()) == 4000);
    CHECK(took < 1.5); /* also with asan */
    for (i = 0; i < 4000u && air()->d.e[i].is_ac; i++) {}
    CHECK(i == 4000u);
    {   /* no callsign twice */
        size_t a, b, twice = 0;
        for (a = 0; a < 4000u; a += 97u)
            for (b = 0; b < 4000u; b++)
                twice += a != b && strcmp(air()->d.e[a].ac.callsign, air()->d.e[b].ac.callsign) == 0;
        CHECK(twice == 0);
    }
    /* it is full, and that is the reason that is given */
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    CHECK(bn_click_on(T(gui_scenario_table_duplicate)));
    bn_wait(0.3);
    CHECK(!bn_sees(T(gui_scenario_why_choose_one)));
    CHECK(bn_sees("4,000") || bn_sees("4000"));
    shot("full");
    bn_close();
}

/* ---- all of them ------------------------------------------------------------------------------------- */

void nothing_lost(const char *to)
{
    static const struct {
        const char *name;
        void (*run)(void);
    } CASES[] = {{"frequency", frequency}, {"half_read", half_read}, {"typed", typed}, {"meanwhile", meanwhile}, {"refused_tab", refused_tab}, {"left", left},
                 {"library", library}, {"no_answer", no_answer}, {"dialog", dialog}, {"menu_and_tabs", menu_and_tabs}, {"figures", figures},
                 {"long_list", long_list}, {"many_rows", many_rows}, {"long_lines", long_lines}, {"briefing", briefing}, {"large", large}, {"too_much", too_much}, {"disk", disk}};
    const char *tmp = getenv("TMPDIR"), *only = getenv("SBXUI_CASE");
    size_t i;
    shots = to;
    snprintf(dir, sizeof dir, "%s/sbxui-lost-%ld", tmp != NULL && tmp[0] ? tmp : "/tmp", (long)getpid());
    for (i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        int had = bn_fails;
        if (only != NULL && strcmp(only, CASES[i].name) != 0)
            continue;
        (void)plat_remove_tree(dir);
        CHECK(plat_mkdir(dir) == 0);
        CHECK(setenv("HOME", dir, 1) == 0); /* nothing of these tests goes to the user's own */
        CASES[i].run();
        if (bn_fails != had)
            printf("lost: %s: %d failed\n", CASES[i].name, bn_fails - had);
    }
    (void)plat_remove_tree(dir);
}
