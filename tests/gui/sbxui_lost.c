/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* That neither editor of the sweatbox window loses work or falls over: a case
 * for each way it once did. SBXUI_ONLY=lost SBXUI_CASE=NAME runs one. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
#include "sweatbox/native.h"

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
    bn_text t;
    size_t n;
    put_eizz();
    begin();
    open_it("EIZZ.airport.json");
    CHECK(bn_click_on("Airport"));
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
    CHECK(bn_find("Tower is added with its number.", 1, 0, &t));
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
        CHECK(bn_sees("not read")); /* in the bar, as long as it is so */
        bn_wait(30.0);
        CHECK(bn_sees("not read"));
        shot(k ? "half-air-1" : "half-apt-1");
        change(tab);
        bn_chord('S', GK_MOD_CMD);
        bn_wait(0.5);
        CHECK(strcmp(get(name), was) == 0); /* asked first */
        CHECK(bn_sees("could not be read"));
        shot(k ? "half-air-2" : "half-apt-2");
        bn_click_on("Cancel");
        bn_wait(0.5);
        CHECK(strcmp(get(name), was) == 0);
        CHECK(bn_sees("not read"));
        /* under another name: the old file stays */
        bn_chord('S', GK_MOD_CMD);
        bn_wait(0.3);
        bn_click_on("Save as another file");
        bn_wait(0.5);
        bn_key(NK_KEY_TEXT_SELECT_ALL);
        bn_type(other);
        bn_key(NK_KEY_ENTER);
        bn_wait(0.5);
        CHECK(strcmp(get(name), was) == 0);
        CHECK(strlen(get(other)) > 100u);
        CHECK(!bn_sees("not read")); /* that one is whole */
        CHECK(!(k ? aed_dirty(air()) : ape_dirty(apt())));
        bn_close();
        /* over it, when that is wanted; and only one question */
        begin();
        open_it(name);
        change(tab);
        bn_chord('S', GK_MOD_CMD);
        bn_wait(0.3);
        bn_click_on("Save anyway");
        bn_wait(0.5);
        CHECK(strcmp(get(name), was) != 0 && strlen(get(name)) > 100u);
        CHECK(!bn_sees("not read"));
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
        bn_click_on("Save");
        bn_wait(0.3);
        CHECK(bn_sees("could not be read") && !sbw_closed(bn_w));
        bn_click_on("Cancel");
        bn_wait(0.3);
        CHECK(!sbw_closed(bn_w) && strcmp(get(name), was) == 0);
        sbw_close(bn_w);
        bn_wait(0.3);
        bn_click_on("Save");
        bn_wait(0.3);
        bn_click_on("Save anyway");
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
    fill("Title", "Just typed");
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
            bn_click_on("Save");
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
            CHECK(strstr(get("scenario-1.autosave"), k == 3 ? "EIN 1?" : "Just typed") != NULL);
            put_z("kept", get("scenario-1.autosave"));
            bn_close();
            CHECK(rename(at("kept"), at("scenario-1.autosave")) == 0);
            begin();
            sbw_go(bn_w, SBW_SCENARIO);
            bn_wait(0.5);
            bn_click_on("Bring it back");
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
            bn_click_on("Save");
            bn_wait(0.3);
            CHECK(!sbw_closed(bn_w)); /* it is not in the file, so the window stays and says so */
            CHECK(bn_sees("EIN 1?"));
            sbw_close(bn_w);
            bn_wait(0.3);
            bn_click_on("Don't save");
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
    CHECK(bn_sees("another program"));
    shot("meanwhile");
    bn_click_on("Cancel");
    bn_wait(0.3);
    CHECK(strcmp(get("s.scenario.json"), OTHERS) == 0 && aed_dirty(air()));
    bn_chord('S', GK_MOD_CMD);
    bn_wait(0.3);
    bn_click_on("Save over it");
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
    fill("After", "soon");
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
    CHECK(!bn_sees("did not close properly"));
    open_it("s.scenario.json");
    change(SBW_SCENARIO);
    sbw_go(bn_w, SBW_CONTROL);
    bn_wait(8.0);
    snprintf(was, sizeof was, "%s", get("scenario-1.autosave"));
    CHECK(strstr(was, "B738") != NULL);
    bn_close(); /* not closed by its user: the copy stays */
    CHECK(strstr(get("scenario-1.autosave"), "B738") != NULL);
    begin();
    CHECK(sbw_tab_shown(bn_w) == SBW_CONTROL);
    bn_wait(0.2);
    CHECK(bn_sees("is in the tab Scenario"));
    shot("left-1");
    sbw_go(bn_w, SBW_SCENARIO);
    bn_wait(0.2);
    bn_click_on("Bring it back");
    bn_frames(1); /* the power goes again, at once: it is still somewhere */
    CHECK(strstr(get("scenario-1.autosave"), "B738") != NULL);
    CHECK(strstr(get("scenario-1.left1"), "B738") == NULL); /* and only once */
    bn_wait(0.5);
    CHECK(aed_dirty(air()) && !bn_sees("Bring it back"));
    /* the file it is from changed meanwhile: that is still known */
    put_z("s.scenario.json", HEAD EIN2 "]}\n");
    bn_chord('S', GK_MOD_CMD);
    bn_wait(0.3);
    CHECK(bn_sees("another program"));
    bn_click_on("Save over it");
    bn_wait(0.3);
    CHECK(strstr(get("s.scenario.json"), "B738") != NULL);
    CHECK(get("scenario-1.autosave")[0] == '\0');
    bn_close();
}

/* ---- all of them ------------------------------------------------------------------------------------- */

void nothing_lost(const char *to)
{
    static const struct {
        const char *name;
        void (*run)(void);
    } CASES[] = {{"frequency", frequency}, {"half_read", half_read}, {"typed", typed}, {"meanwhile", meanwhile}, {"refused_tab", refused_tab}, {"left", left}};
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
