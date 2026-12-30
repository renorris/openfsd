/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Somebody who does anything at all in the two editors of the sweatbox window,
 * and in a session that spans several airports, which come and go, too:
 * clicks and drags everywhere, on any word, keys, texts that fit nowhere,
 * another program's clipboard, a network that comes and goes. Nothing may fall
 * over (it runs with the sanitizers, too); a document that is written, read
 * and written is the same; undone to the beginning and redone it is the same;
 * and after a crash it is there again. The same every time: the seeds are
 * fixed; those above 100 have several airports. SBXUI_ONLY=any SBXUI_SEED=N
 * SBXUI_STEPS=N runs one of them, for as long as one wants, and SBXUI_SAY=1
 * prints what is done.
 */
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
#include "gui/ui_sbxctl.h"
#include "sbxui.h"
#include "sweatbox/native.h"
#include "text/gui.h"

#define SEEDS 5
#define SEEDS_MANY 4 /* 101 and on: with several airports */
#define STEPS 220

static char dir[400];
static uint64_t state;
static char did[160]; /* the last thing, for a failure */
static int say_it, outside, many;
static int wide, high; /* of the window */
static float scale;

static unsigned rnd(unsigned n)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return (unsigned)((state >> 11) % n);
}

static const char *at(const char *name)
{
    static char z[2][600];
    static int i;
    i = !i;
    snprintf(z[i], sizeof z[i], "%s/%s", dir, name);
    return z[i];
}

static void put(const char *name, const void *p, size_t n)
{
    FILE *f = fopen(at(name), "wb");
    CHECK(f != NULL && fwrite(p, 1, n, f) == n);
    if (f != NULL)
        fclose(f);
}

static ape *apt(void) { return (ape *)(uintptr_t)sbx_apt_model(sbw_tab_state(bn_w, SBW_AIRPORT)); }
static aed *air(void) { return (aed *)(uintptr_t)sbx_air_model(sbw_tab_state(bn_w, SBW_SCENARIO)); }

/* A document as its file would be. 0, or -1: it cannot be written as it is. */
static int written(int scenario, buf *out)
{
    sbx_air d;
    int rc;
    buf_init(out, SBX_COPY_MAX);
    if (!scenario)
        return sbx_airport_write(&apt()->now.d, out);
    aed_update(air());
    if (aed_document(air(), &d) != 0)
        return -1;
    if (d.airport[0] == '\0' && air()->apt != NULL) /* the file names the one that is shown */
        memcpy(d.airport, air()->apt->icao, sizeof d.airport);
    rc = sbx_scenario_write(&d, out);
    sbx_air_free(&d);
    return rc;
}

static void same(int scenario, const buf *a, const buf *b, const char *when)
{
    int ok = a->len == b->len && (a->len == 0 || memcmp(a->p, b->p, a->len) == 0);
    CHECK(ok);
    if (!ok) {
        printf("any: the %s %s is another one (after: %s)\n", scenario ? "scenario" : "airport", when, did);
        put("one.txt", a->p, a->len);
        put("other.txt", b->p, b->len);
    }
}

static void read_again(void)
{
    int k;
    for (k = 0; k < 2; k++) {
        buf a, b;
        int rc;
        if (written(k, &a) != 0) {
            buf_free(&a);
            continue;
        }
        buf_init(&b, SBX_COPY_MAX);
        if (k) {
            sbx_air d;
            rc = sbx_scenario_read(buf_slice(&a), &d, NULL, NULL);
            if (rc == 0) {
                rc = sbx_scenario_write(&d, &b);
                sbx_air_free(&d);
            }
        } else {
            sbx_apt d;
            rc = sbx_airport_read(buf_slice(&a), &d, NULL, NULL);
            if (rc == 0) {
                rc = sbx_airport_write(&d, &b);
                sbx_apt_free(&d);
            }
        }
        CHECK(rc == 0);
        if (rc == 0)
            same(k, &a, &b, "read from its file");
        buf_free(&a);
        buf_free(&b);
    }
}

static void back_and_forth(void)
{
    int k = (int)rnd(2), n = 0, i, rc;
    buf a, b;
    if (k)
        (void)aed_cancel(air());
    else {
        (void)ape_cancel(apt());
        (void)ape_cancel(apt());
        if (apt()->ndraft > 0)
            return;
    }
    rc = written(k, &a);
    while (n < 5000 && (k ? aed_undo(air()) : ape_undo(apt())) == 0)
        n++;
    for (i = 0; i < n; i++)
        CHECK((k ? aed_redo(air()) : ape_redo(apt())) == 0);
    if (rc == 0) {
        CHECK(written(k, &b) == 0);
        same(k, &a, &b, "undone and redone");
        buf_free(&b);
    }
    buf_free(&a);
    bn_frames(2);
}

static void begin(void)
{
    bn_open(wide, high, scale, at("sweatbox.conf"));
    bn_wait(0.2);
}

/* A crash: the window is gone without having been closed. What was in it is offered, and is the same. */
static void crash(void)
{
    buf was[2];
    int dirty[2], ok[2], k;
    bn_wait(9.0);
    for (k = 0; k < 2; k++) {
        /* what is typed in a field comes back into the document, if it is right */
        (void)edk_flush((edk *)(uintptr_t)(k ? sbx_air_kit(sbw_tab_state(bn_w, SBW_SCENARIO)) : sbx_apt_kit(sbw_tab_state(bn_w, SBW_AIRPORT))));
        ok[k] = written(k, &was[k]) == 0;
        dirty[k] = k ? aed_dirty(air()) : ape_dirty(apt());
    }
    bn_close();
    begin();
    for (k = 0; k < 2; k++) {
        buf now;
        if (dirty[k] && ok[k]) {
            sbw_go(bn_w, k ? SBW_SCENARIO : SBW_AIRPORT);
            bn_wait(0.3);
            CHECK(bn_click_on(T(gui_edit_left_back)));
            bn_wait(0.6);
            CHECK(written(k, &now) == 0);
            same(k, &was[k], &now, "after a crash");
            buf_free(&now);
        }
        buf_free(&was[k]);
    }
    bn_close();
}

/* A person's files are none of ours: the dialog may not leave the test's own directory. */
static void stay_here(void)
{
    const char *z = sbw_file_dir(bn_w);
    if (z == NULL || strncmp(z, dir, strlen(dir)) == 0)
        return;
    outside = 1;
    bn_chord(GK_ESC, 0);
    bn_chord(GK_ESC, 0);
    CHECK(sbw_file_dir(bn_w) == NULL);
}

static void note(const char *what, const char *z, int a, int b)
{
    snprintf(did, sizeof did, "%s \"%.60s\" %d %d", what, z, a, b);
    if (say_it)
        printf("  %s\n", did);
}

/* What only a session with several airports has: the way from one to another, and a server that has its own mind. */
static void step_airports(void)
{
    static const char *const NAME[] = {"eizz", "eiza", "eizb", "eizc", "eizd", "eize", "eizf", "zzma", "zzsm", "merr", "qqqq", "zz", "made", "", "no such place", "EIZA off"},
                            *const LINE[] = {"airport eizc", "airport eiza off", "center eizb", "airport eizz", "add i l j eizb/28r 8", "add i l j @eiza/104", "@eizc/b", "airports", "airport"};
    ctl *t = sbw_tab_state(bn_w, SBW_CONTROL);
    const unsigned what = rnd(16);
    const char *z;
    int k;
    switch (what) {
    case 0:
    case 1:
    case 2:
        z = NAME[rnd((unsigned)(sizeof NAME / sizeof NAME[0]))];
        k = (int)rnd(4);
        note("go to", z, k, 0);
        bn_chord('1', GK_MOD_CMD);
        bn_chord('K', GK_MOD_CMD);
        bn_type(z);
        if (k == 1)
            bn_hold(NK_KEY_SHIFT, 1);
        if (k == 2)
            bn_key(NK_KEY_DOWN);
        if (k != 3)
            bn_key(NK_KEY_ENTER);
        bn_hold(NK_KEY_SHIFT, 0);
        break;
    case 3:
    case 4:
        note("F2, F3", "", (int)what, 0);
        bn_chord(GK_F1 + (int)what - 2, 0);
        break;
    case 5:
        z = LINE[rnd((unsigned)(sizeof LINE / sizeof LINE[0]))];
        note("say", z, 0, 0);
        bn_chord('1', GK_MOD_CMD);
        bn_chord(GK_ESC, 0);
        bn_type(z);
        bn_key(NK_KEY_ENTER);
        break;
    case 6:
        k = 1 + (int)rnd(6);
        note("the server adds", desk_apt_no(k)->icao, k, 0);
        if (rnd(4))
            (void)desk_add(desk_apt_no(k)->icao, desk_apt_no(k), (int)rnd(2));
        else { /* its layout is still to come; where it is may be known */
            v2_sbx_airport *r = desk_add(desk_apt_no(k)->icao, NULL, (int)rnd(2));
            const sbx_pt p = desk_at_no(k, 0, 0);
            if (r != NULL && rnd(3)) {
                r->lat_e7 = (int32_t)(p.lat * 1e7);
                r->lon_e7 = (int32_t)(p.lon * 1e7);
            }
        }
        break;
    case 7:
        k = desk_nmore > 0 ? (int)rnd((unsigned)desk_nmore) : 0;
        if (desk_nmore > 0 && desk_more[k].session == desk_current) {
            char icao[8];
            snprintf(icao, sizeof icao, "%s", desk_more[k].r.icao);
            note("the server drops", icao, 0, 0);
            desk_drop(icao);
        }
        break;
    case 8:
        k = (int)rnd(5);
        note("the server's airports", "", k, 0);
        desk_source.state = (uint8_t)k;
        desk_source.percent = (uint8_t)rnd(101);
        desk_tell();
        break;
    case 9:
        if (desk_nac > 0) { /* it lands somewhere else */
            v2_sbx_aircraft *a = &desk_ac[rnd((unsigned)desk_nac)];
            k = (int)rnd(7);
            note("is at", a->callsign, k, 0);
            snprintf(a->at, sizeof a->at, "%.7s", k == 0 ? "" : desk_apt_no(k)->icao);
            desk_tell();
        }
        break;
    case 10:
        note("the server refuses", "", 0, 0);
        desk_refuse(rnd(2) ? "airport" : "center", "The session has too many airports.");
        break;
    case 11:
        if (desk_nac > 0) {
            k = (int)rnd((unsigned)desk_nac);
            note("select", desk_ac[k].callsign, 0, 0);
            bn_chord('1', GK_MOD_CMD);
            ctl_select(t, desk_ac[k].session, 1);
        }
        break;
    case 12:
        note("look", "", 0, 0);
        bn_chord('1', GK_MOD_CMD);
        bn_chord(rnd(2) ? '0' : '9', GK_MOD_CMD);
        break;
    case 13:
        note("a new aircraft", "", 0, 0);
        bn_chord('1', GK_MOD_CMD);
        bn_chord('N', GK_MOD_CMD);
        break;
    default:
        note("rest", "", 0, 0);
        bn_wait(1.0);
        break;
    }
    bn_frames(1 + (int)rnd(4));
}

static void step(void)
{
    static const char *const TEXT[] = {"EIN12", "A320", "101", "final 28R 8", "radial 200 6 1500", "53.42 -6.27", "FL240", "IFR", "1:30", "", "-1", "99999999999", "1e3", "1,5",
                                       "\xc3\xa9t\xc3\xa9", "taxi a b 28r; hold", "EIDW", "GA1", "A", "B", "9/27", "09L/27R", "10", "2.4W", "13E", "0", "360", "-0", "nan", "inf",
                                       "0x10", " ", "EIZZ", "N53.42 W6.27", "90 180", "-90 -180", "89.9999 179.9999", "t", "p", "h", "r", "v", "w"},
                            *const CLIP[] = {"EIN12:A320:J:I:EIZZ:EGLL:24000:PESIT UN16:/v/:2000:N:53.41672:-6.27984:240:0:273\r\n", "A\tB\tC\r\nD\tE\tF\r\n",
                                             "\"quoted\"\t\"with \"\"two\"\"\"\n", "\x01\x02\x03", "\xff\xfe\x80 bad", "line1\nline2\nline3",
                                             "{\"format\":\"openfsd scenario\",\"version\":1,\"aircraft\":[{\"callsign\":\"X1\",\"type\":\"A320\",\"at\":{\"stand\":\"104\"}}]}",
                                             "\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t", "EIN1\nEIN2\nEIN3\nEIN4", "::::::::::::::::", ""};
    static const int KEY[] = {NK_KEY_ENTER, NK_KEY_TAB, NK_KEY_UP, NK_KEY_DOWN, NK_KEY_LEFT, NK_KEY_RIGHT, NK_KEY_DEL, NK_KEY_BACKSPACE, NK_KEY_TEXT_UNDO, NK_KEY_TEXT_REDO, NK_KEY_COPY,
                              NK_KEY_CUT, NK_KEY_PASTE, NK_KEY_TEXT_SELECT_ALL, NK_KEY_SCROLL_UP, NK_KEY_SCROLL_DOWN, NK_KEY_SCROLL_START, NK_KEY_SCROLL_END, NK_KEY_TEXT_LINE_START,
                              NK_KEY_TEXT_LINE_END},
                     CHORD[] = {'S', 'N', 'O', '1', '2', '3', '2', '3', 'D', 'F', 'G', 'A', 'E', 'L', 'R', 'I', 'M', GK_ESC, GK_ESC, GK_ESC, GK_F1, GK_INSERT, GK_PAUSE, GK_F1 + 1},
                     NET[] = {SBW_ONLINE, SBW_ONLINE, SBW_LOST, SBW_FAILED, SBW_CONNECTING};
#define ANY(v) (v)[rnd((unsigned)(sizeof(v) / sizeof(v)[0]))]
    unsigned what = rnd(100);
    int x = (int)rnd((unsigned)wide), y = rnd(3) == 0 ? 40 + (int)rnd(40) : (int)rnd((unsigned)high), x1 = (int)rnd((unsigned)wide), y1 = (int)rnd((unsigned)high), n = 0;
    bn_text t;
    const char *z;
    if (what < 25) {
        note("click", "", x, y);
        bn_click((float)x, (float)y);
    } else if (what < 45) { /* on some word */
        while (bn_find("", 0, n, NULL))
            n++;
        if (n > 0 && bn_find("", 0, (int)rnd((unsigned)n), &t)) {
            note("click on", t.text, (int)t.r.x, (int)t.r.y);
            bn_click(t.r.x + t.r.w / 2.0f, t.r.y + t.r.h / 2.0f);
        }
    } else if (what < 50) {
        note("drag", "", x, y);
        bn_drag((float)x, (float)y, (float)x1, (float)y1);
    } else if (what < 53) {
        note("right click", "", x, y);
        bn_move((float)x, (float)y);
        bn_press(NK_BUTTON_RIGHT, 1);
        bn_press(NK_BUTTON_RIGHT, 0);
        bn_frames(0);
    } else if (what < 55) {
        note("twice", "", x, y);
        bn_click((float)x, (float)y);
        bn_click((float)x, (float)y);
    } else if (what < 65) {
        z = ANY(TEXT);
        note("type", z, 0, 0);
        bn_type(z);
    } else if (what < 82) {
        int k = ANY(KEY), shift = rnd(4) == 0;
        if (k == NK_KEY_PASTE && rnd(2))
            bn_clip_put(ANY(CLIP));
        note("key", "", k, shift);
        if (shift)
            bn_hold(NK_KEY_SHIFT, 1);
        bn_key(k);
        if (shift)
            bn_hold(NK_KEY_SHIFT, 0);
    } else if (what < 90) {
        int k = ANY(CHORD), mods = k < 256 ? GK_MOD_CMD | (rnd(4) == 0 ? GK_MOD_SHIFT : 0) : 0;
        note("chord", "", k, mods);
        bn_chord(k, mods);
    } else if (what < 93) {
        note("wheel", "", x, y);
        bn_move((float)x, (float)y);
        bn_wheel(rnd(2) ? 3.0f : -3.0f);
    } else if (what < 95) {
        n = ANY(NET);
        note("net", "", n, 0);
        bn_net(n, "why");
    } else if (what < 96) {
        n = (int)rnd(3);
        note(n < 2 ? "drop a file" : "close", "", n, 0);
        if (n < 2)
            sbw_drop(bn_w, at(n ? "EIZZ.airport.json" : "e.air"));
        else
            sbw_close(bn_w);
        bn_frames(3);
    } else if (what < 97) {
        note("quickly", "", 0, 0);
        if (sbw_file_dir(bn_w) != NULL || outside)
            return;
        bn_rush(1);
        for (n = 0; n < 6; n++) {
            bn_click((float)rnd((unsigned)wide), (float)rnd((unsigned)high));
            bn_type("x");
            bn_key(NK_KEY_ENTER);
        }
        bn_rush(0);
    } else if (what < 98) {
        note("undo and redo all", "", 0, 0);
        back_and_forth();
    } else if (what < 99) {
        note("shift and click", "", x, y);
        bn_hold(NK_KEY_SHIFT, 1);
        bn_click((float)x, (float)y);
        bn_hold(NK_KEY_SHIFT, 0);
    } else {
        note("wait", "", 0, 0);
        bn_wait(1.0 + (double)rnd(3));
    }
    if (sbw_closed(bn_w)) { /* it closed properly: a new one */
        bn_close();
        begin();
    }
    if (many && rnd(3) == 0)
        step_airports();
    stay_here();
    { /* X-Plane's data is read by a thread: the same every time only if it is waited for */
        sxp *page = sbx_apt_xplane(sbw_tab_state(bn_w, SBW_AIRPORT));
        for (n = 0; page != NULL && n < 5000 && (xpd_state(sxp_data(page)) == XPD_LISTING || xpd_busy(sxp_data(page))); n++) {
            struct timespec ms = {0, 1000000};
            (void)nanosleep(&ms, NULL);
            (void)xpd_poll(sxp_data(page));
        }
    }
}

/* An X-Plane in the home directory, with our made-up airports. */
static void xplane(void)
{
    static const char *const D[] = {"X-Plane 12", "X-Plane 12/Global Scenery", "X-Plane 12/Global Scenery/Global Airports",
                                    "X-Plane 12/Global Scenery/Global Airports/Earth nav data"};
    size_t i;
    buf b;
    for (i = 0; i < sizeof D / sizeof D[0]; i++)
        CHECK(plat_mkdir(at(D[i])) == 0);
    buf_init(&b, 1u << 20);
    CHECK(gft_read("tests/fixtures/sweatbox/made-up.apt.dat", 1u << 20, &b) == 0);
    put("X-Plane 12/Global Scenery/Global Airports/Earth nav data/apt.dat", b.p, b.len);
    buf_free(&b);
}

static void session(unsigned seed, int steps)
{
    static const char TWO[] = "; Evening\r\nEIN12:A320:J:I:EIZZ:EGLL:24000:PESIT UN16:/v/:2000:N:53.41672:-6.27984:240:0:273\r\n"
                              "RYR9:B738:J:I:LEMD:EIZZ:36000:DCT:/v/:2000:N:53.42500:-5.98000:2900:170:280\r\n";
    int i, had = bn_fails;
    buf b;
    state = (uint64_t)seed * 2654435761u + 88172645463325252u;
    outside = 0;
    many = seed > 100u;
    wide = seed % 3u == 1u ? 1360 : 1000;
    high = seed % 3u == 1u ? 860 : 700;
    scale = seed % 3u == 0u ? 2.0f : 1.0f;
    (void)plat_remove_tree(dir);
    CHECK(plat_mkdir(dir) == 0 && setenv("HOME", dir, 1) == 0);
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_airport_write(desk_apt(1), &b) == 0);
    put("EIZZ.airport.json", b.p, b.len);
    buf_free(&b);
    put("e.air", TWO, sizeof TWO - 1u);
    xplane();
    begin();
    sbw_open(bn_w, at("EIZZ.airport.json"));
    bn_wait(0.3);
    sbw_open(bn_w, at("e.air"));
    bn_wait(0.3);
    desk_reset();
    if (many) {
        bn_net(SBW_ONLINE, "");
        desk_scene_at(1 + (int)rnd(6), (int)rnd(40));
        bn_control();
    } else if (rnd(2)) {
        bn_net(SBW_ONLINE, "");
        desk_scene(12);
    }
    for (i = 0; i < steps && bn_fails == had; i++) {
        step();
        if (i % 25 == 24)
            read_again();
    }
    if (bn_fails == had)
        crash();
    else {
        printf("any: seed %u, step %d, after: %s\n", seed, i, did);
        bn_close();
    }
}

void anything(void)
{
    const char *tmp = getenv("TMPDIR"), *seed = getenv("SBXUI_SEED"), *steps = getenv("SBXUI_STEPS");
    unsigned i, n = steps != NULL ? (unsigned)strtoul(steps, NULL, 10) : STEPS;
    say_it = getenv("SBXUI_SAY") != NULL;
    snprintf(dir, sizeof dir, "%s/sbxui-any-%ld", tmp != NULL && tmp[0] ? tmp : "/tmp", (long)getpid());
    if (seed != NULL)
        session((unsigned)strtoul(seed, NULL, 10), (int)n);
    else
        for (i = 1; i <= SEEDS; i++)
            session(i, (int)n);
    for (i = 101; seed == NULL && i <= 100 + SEEDS_MANY; i++)
        session(i, (int)n);
    if (getenv("SBXUI_KEEP") == NULL)
        (void)plat_remove_tree(dir);
}
