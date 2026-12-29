/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The airport builder's screen, used like a person does (bench.h). */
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
#include "gui/sbxeds.h"
#include "sbxui.h"
#include "sweatbox/native.h"
#include "text/gui.h"

static const char *shots;
static char made[400]; /* a text with its values put in */
#define TEXT(...) ((void)text_snprintf(made, sizeof made, __VA_ARGS__), made)
static char dir[400];
static int others_text; /* names in it are not the test's: they may be too long */

static void corpus_dir(const char *path);

static void shot(const char *name)
{
    char z[600];
    CHECK(bn_cut_text() == 0);
    CHECK(editor_in_line(T(gui_airport_begin_title)));
    CHECK(sbx_apt_kit(sbw_tab_state(bn_w, SBW_AIRPORT))->unsaid == 0); /* every grey button says why */
    if (!others_text)
        CHECK(bn_dots() == 0);
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/apt-%s.png", shots, name);
    (void)bn_shot(z);
}

static const ape *model(void) { return sbx_apt_model(sbw_tab_state(bn_w, SBW_AIRPORT)); }
static const sbx_apt *doc(void) { return &model()->now.d; }

/* A place, in feet from the middle of EIZZ, on the screen. */
static void at(double east, double north, float *x, float *y)
{
    const sbc *c = sbx_apt_map(sbw_tab_state(bn_w, SBW_AIRPORT));
    double px, py;
    sbv_screen(sbc_view(c), sbc_xy(c, desk_at(east, north)), &px, &py);
    *x = (float)px;
    *y = (float)py;
}

static void click_at(double east, double north)
{
    float x, y;
    at(east, north, &x, &y);
    bn_click(x, y);
    bn_wait(0.6); /* not a double click with the next one */
}

static const sbx_surface *named(sbx_kind k, const char *name)
{
    size_t i;
    for (i = 0; i < doc()->ns; i++)
        if (doc()->s[i].kind == k && strcmp(doc()->s[i].name, name) == 0)
            return &doc()->s[i];
    return NULL;
}

static int same(const sbx_apt *a, const sbx_apt *b)
{
    buf x, y;
    int rc;
    buf_init(&x, SBX_FILE_MAX);
    buf_init(&y, SBX_FILE_MAX);
    rc = sbx_airport_write(a, &x) == 0 && sbx_airport_write(b, &y) == 0 && x.len == y.len && memcmp(x.p, y.p, x.len) == 0;
    buf_free(&x);
    buf_free(&y);
    return rc;
}

/* What is in a file, as an airport. */
static int read_file(const char *name, sbx_apt *a)
{
    char z[600];
    buf b;
    sbx_issues bad;
    int rc;
    snprintf(z, sizeof z, "%s/%s", dir, name);
    buf_init(&b, SBX_FILE_MAX);
    if (gft_read(z, SBX_FILE_MAX, &b) != 0) {
        buf_free(&b);
        return -1;
    }
    sbx_issues_init(&bad);
    rc = sbx_airport_read(buf_slice(&b), a, &bad, NULL);
    sbx_issues_free(&bad);
    buf_free(&b);
    return rc;
}

/* EIZZ, as if it came from the server. */
static void eizz(void)
{
    buf b;
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_airport_write(desk_apt(1), &b) == 0);
    sbw_open_text(bn_w, SBW_AIRPORT, "EIZZ", buf_slice(&b));
    buf_free(&b);
    bn_wait(0.5);
}

/* The field beside a label of the panel: click it, type instead of what is there. */
static void fill(const char *label, const char *text)
{
    bn_text t;
    if (!bn_find(label, 1, 0, &t)) {
        fprintf(stderr, "no field \"%s\"\n", label);
        CHECK(0);
        return;
    }
    bn_click(t.r.x + 110.0f, t.r.y + 6.0f);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    if (text[0])
        bn_type(text);
    else
        bn_key(NK_KEY_BACKSPACE);
}

static int slice_find(slice in, const char *z)
{
    size_t i, n = strlen(z);
    for (i = 0; i + n <= in.n; i++)
        if (memcmp(in.p + i, z, n) == 0)
            return 1;
    return 0;
}

static void conf(char *out, size_t cap) { snprintf(out, cap, "%s/sweatbox.conf", dir); }

/* ---- the workflows -------------------------------------------------------------------------- */

/* An airport drawn from nothing, saved, and read again. */
static void from_nothing(void)
{
    char z[600];
    float x, y;
    sbx_apt a;
    const sbx_surface *q;
    const sbv_view *v;
    sbv_view seen;
    size_t n;
    conf(z, sizeof z);
    bn_open(1360, 860, 1.0f, z);
    sbw_go(bn_w, SBW_AIRPORT);
    bn_frames(3);
    fill(T(gui_airport_begin_draw), ""); /* only brings the mouse there */
    {
        bn_text t;
        CHECK(bn_find("EIDW", 1, 0, &t));
        bn_click(t.r.x + 4.0f, t.r.y + 4.0f);
        bn_type("EIYY");
        bn_key(NK_KEY_TAB);
        bn_type("nowhere");
        bn_key(NK_KEY_ENTER);
        CHECK(bn_says(T(gui_airport_why_new_place)));
        shot("new-refused");
        bn_key(NK_KEY_TEXT_SELECT_ALL);
        bn_type("53.42 -6.27");
        bn_key(NK_KEY_ENTER);
        CHECK(!bn_says(T(gui_airport_why_new_place)));
    }
    CHECK(bn_click_on(T(gui_airport_begin_draw_begin)));
    CHECK(strcmp(doc()->icao, "EIYY") == 0);
    CHECK(model()->tool == APE_T_RUNWAY);
    CHECK(bn_sees(T(gui_edit_bar_new_airport)) && bn_sees(T(gui_edit_bar_state_new)));
    shot("new-1-empty");
    click_at(-3000, 800);
    at(3000, 800, &x, &y);
    bn_move(x, y);
    bn_frames(3);
    shot("new-2-runway");
    CHECK(bn_says(TEXT(T(gui_airport_map_drawn), "%s", "090\xc2\xb0", "%s")));
    click_at(3000, 800);
    CHECK(doc()->ns == 1 && doc()->s[0].kind == SBX_RUNWAY);
    seen = *sbc_view(sbx_apt_map(sbw_tab_state(bn_w, SBW_AIRPORT)));
    CHECK(seen.ppf * 6000.0 > 600.0); /* it fills the map */
    shot("new-2b-fitted");
    CHECK(strcmp(doc()->s[0].name, "9") == 0 || strcmp(doc()->s[0].name, "09") == 0);
    /* a parallel taxiway with an end on the runway, and a stub across */
    bn_type("t");
    CHECK(model()->tool == APE_T_TAXIWAY);
    click_at(-3000, 800);
    click_at(-3000, 200);
    click_at(3000, 200);
    at(3000, 800, &x, &y);
    bn_move(x + 3.0f, y + 2.0f); /* near enough: it lands on the runway's end */
    bn_frames(3);
    CHECK(bn_says(TEXT(T(gui_airport_map_meets), "9%s")));
    shot("new-3-taxiway");
    bn_click(x + 3.0f, y + 2.0f);
    bn_key(NK_KEY_ENTER);
    q = named(SBX_TAXIWAY, "A");
    CHECK(q != NULL && q->npt == 4);
    v = sbc_view(sbx_apt_map(sbw_tab_state(bn_w, SBW_AIRPORT)));
    CHECK(fabs(v->ppf / seen.ppf - 1.0) < 1e-6 && fabs(v->cx - seen.cx) < 1.0 && fabs(v->cy - seen.cy) < 1.0); /* and stays */
    CHECK(q != NULL && sbx_dist_ft(q->pt[3], doc()->s[0].pt[1]) < 1.0);
    click_at(0, 800);
    click_at(0, -200);
    CHECK(bn_click_on(T(gui_airport_card_done)));
    q = named(SBX_TAXIWAY, "B");
    CHECK(q != NULL && q->npt == 3); /* a point where it crosses A */
    CHECK(doc()->s[0].npt == 3);     /* and one on the runway */
    n = doc()->ns;
    bn_type("p");
    click_at(-200, -100);
    click_at(-200, -300);
    click_at(-200, -500);
    CHECK(doc()->ns == n + 3u && named(SBX_PARKING, "P1") != NULL && named(SBX_PARKING, "P3") != NULL);
    bn_type("h");
    click_at(0, 550);
    CHECK(doc()->ns == n + 4u);
    CHECK(doc()->s[doc()->ns - 1u].kind == SBX_HOLD && doc()->s[doc()->ns - 1u].hold_runway[0] != '\0');
    bn_wait(0.5);
    CHECK(model()->issues.errors == 0);
    shot("new-4-stands");
    /* the route */
    bn_type("w");
    click_at(-200, -100);
    CHECK(strcmp(model()->route.from, "P1") == 0);
    at(0, 0, &x, &y); /* what a click would make of it, up to the mouse */
    bn_move(x, y);
    bn_frames(3);
    CHECK(model()->route.next_ok && model()->route.path[0] == '\0' && strncmp(model()->route.next, "B ", 2) == 0);
    bn_click(x, y);
    bn_frames(3);
    CHECK(model()->route.ok && strcmp(model()->route.path, model()->route.next) == 0);
    at(-1500, 200, &x, &y);
    bn_move(x, y);
    bn_frames(3);
    CHECK(model()->route.next_ok && strncmp(model()->route.next, "B A ", 4) == 0 && strncmp(model()->route.path, "B A", 3) != 0);
    CHECK(model()->route.next_r.length_ft > model()->route.r.length_ft + 1000.0);
    shot("new-5-next");
    CHECK(bn_click_on(T(gui_airport_card_clear)));
    click_at(-200, -100);
    CHECK(bn_click_on("A B 27"));
    bn_type("b a 9");
    bn_wait(0.2);
    CHECK(model()->route.path[0] != '\0');
    shot("new-5-route");
    /* back to nothing and forth again: the same airport */
    {
        sbx_apt was;
        int steps = 0;
        sbx_apt_init(&was);
        CHECK(sbx_apt_copy(&was, doc()) == 0);
        bn_type("");
        bn_click(700.0f, 700.0f);
        while (model()->npast > 0 && steps++ < 100)
            bn_key(NK_KEY_TEXT_UNDO);
        CHECK(doc()->ns == 0);
        while (model()->nfuture > 0 && steps++ < 200)
            bn_key(NK_KEY_TEXT_REDO);
        CHECK(same(doc(), &was));
        sbx_apt_free(&was);
    }
    /* saved under a name */
    bn_chord('S', GK_MOD_CMD);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    snprintf(z, sizeof z, "%s/EIYY", dir);
    bn_type(z);
    shot("new-6-save");
    bn_key(NK_KEY_ENTER);
    bn_wait(0.3);
    CHECK(!ape_dirty(model()));
    CHECK(bn_count(T(gui_edit_bar_state_saved)) == 1 && bn_count("EIYY.airport.json") == 1);
    CHECK(read_file("EIYY.airport.json", &a) == 0 && same(&a, doc()));
    sbx_apt_free(&a);
    CHECK(sbw_closed(bn_w) == 0);
    sbw_close(bn_w);
    bn_frames(3);
    CHECK(sbw_closed(bn_w) == 1); /* nothing unsaved: nothing asked */
    bn_close();
}

/* The panel: every field, what is refused, and undo from the keyboard. */
static void panel_fields(void)
{
    bn_open(1360, 860, 1.0f, "");
    sbw_go(bn_w, SBW_AIRPORT);
    bn_frames(3);
    eizz();
    click_at(-2000, 1700);
    CHECK(bn_sees(TEXT(T(gui_airport_name_taxiway), "A")));
    shot("panel-taxiway");
    fill(T(gui_airport_chosen_name), "B");
    bn_key(NK_KEY_ENTER);
    CHECK(named(SBX_TAXIWAY, "A") == NULL); /* now a part of B */
    CHECK(bn_count(TEXT(TN(gui_edit_bar_state_changes, 1), 1)) == 1);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(named(SBX_TAXIWAY, "A") != NULL);
    fill(T(gui_airport_chosen_name), "10L");
    bn_key(NK_KEY_ENTER);
    CHECK(named(SBX_TAXIWAY, "A") != NULL);
    shot("panel-refused");
    bn_chord(GK_ESC, 0);
    fill(T(gui_airport_chosen_width), "75");
    bn_click(700.0f, 800.0f); /* what is typed is kept when the mouse goes elsewhere */
    CHECK(named(SBX_TAXIWAY, "A") != NULL && named(SBX_TAXIWAY, "A")->width_ft == 75.0);
    { /* its notes are chosen, and then the field is about another taxiway, which has none */
        bn_text t;
        size_t ns = doc()->ns;
        click_at(-2000, 1700);
        CHECK(bn_find(T(gui_airport_chosen_notes), 1, 0, &t));
        bn_click(t.r.x + 30.0f, t.r.y + 34.0f);
        bn_type("closed at night");
        bn_key(NK_KEY_TEXT_SELECT_ALL);
        bn_chord('D', GK_MOD_CMD);
        CHECK(doc()->ns == ns + 1u && doc()->s[ns].lead == NULL);
        CHECK(named(SBX_TAXIWAY, "A") != NULL && strcmp(named(SBX_TAXIWAY, "A")->lead, "closed at night") == 0);
        bn_type("wide");
        bn_chord(GK_ESC, 0);
        while (doc()->ns > ns)
            bn_key(NK_KEY_TEXT_UNDO);
    }
    click_at(0, 2600);
    CHECK(bn_sees(TEXT(T(gui_airport_name_runway), "10L/28R")));
    shot("panel-runway");
    fill(TEXT(T(gui_airport_runway_threshold), "28R"), "500");
    bn_key(NK_KEY_TAB);
    CHECK(named(SBX_RUNWAY, "10L")->displaced_ft[1] == 500.0);
    CHECK(bn_click_on(T(gui_airport_runway_exit_left)));
    CHECK(named(SBX_RUNWAY, "10L")->turnoff != 0);
    bn_key(NK_KEY_TEXT_UNDO);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(named(SBX_RUNWAY, "10L")->displaced_ft[1] == desk_apt(1)->s[0].displaced_ft[1]);
    /* the airport itself */
    CHECK(bn_click_on(T(gui_airport_panel_airport)));
    fill(T(gui_airport_head_name), "Test field");
    fill(T(gui_airport_head_variation), "2.5E");
    fill(T(gui_airport_head_code), "EIXX");
    bn_key(NK_KEY_ENTER);
    bn_frames(3);
    CHECK(strcmp(doc()->name, "Test field") == 0);
    CHECK(fabs(doc()->magvar + 2.5) < 1e-9);
    CHECK(strcmp(doc()->icao, "EIXX") == 0);
    {
        const sbv_view *v = sbc_view(sbx_apt_map(sbw_tab_state(bn_w, SBW_AIRPORT)));
        double ppf = v->ppf, cx = v->cx, cy = v->cy;
        fill(T(gui_airport_head_code), "KXYZ");
        bn_key(NK_KEY_ENTER);
        bn_frames(3);
        v = sbc_view(sbx_apt_map(sbw_tab_state(bn_w, SBW_AIRPORT)));
        CHECK(fabs(v->ppf / ppf - 1.0) < 1e-3 && fabs(v->cx - cx) < 20.0 && fabs(v->cy - cy) < 20.0);
    }
    shot("panel-airport");
    bn_close();
}

/* The mouse on the map: choosing, moving, points, the box, the menu. */
static void by_hand(void)
{
    float x, y, x1, y1;
    sbx_pt was;
    const sbx_surface *q;
    size_t n;
    sbx_apt first;
    bn_open(1360, 860, 1.0f, "");
    sbw_go(bn_w, SBW_AIRPORT);
    bn_frames(3);
    eizz();
    sbx_apt_init(&first);
    CHECK(sbx_apt_copy(&first, doc()) == 0);
    /* the bend of L moves, and only that */
    click_at(2600, 300);
    q = named(SBX_TAXIWAY, "L");
    CHECK(q != NULL && ape_touched(model(), (int)(q - doc()->s)) == 2);
    shot("hand-chosen");
    was = q->pt[1];
    at(2700, -300, &x, &y);
    at(2900, -500, &x1, &y1);
    bn_drag(x, y, x1, y1);
    q = named(SBX_TAXIWAY, "L");
    CHECK(sbx_dist_ft(was, q->pt[1]) > 200.0 && q->npt == 4);
    CHECK(model()->npast == 1);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(same(doc(), &first));
    /* a press that is held shows it on the way */
    at(2700, -300, &x, &y);
    bn_move(x, y);
    bn_press(NK_BUTTON_LEFT, 1);
    bn_frames(2);
    at(3000, -1000, &x1, &y1);
    bn_move((x + x1) / 2.0f, (y + y1) / 2.0f);
    bn_frames(2);
    bn_move(x1, y1);
    bn_frames(2);
    shot("hand-drag");
    bn_chord(GK_ESC, 0); /* given up in the middle */
    bn_press(NK_BUTTON_LEFT, 0);
    bn_frames(0);
    CHECK(same(doc(), &first));
    /* an intersection moves with everything on it */
    click_at(-2000, -1900);
    at(-1500, -1900, &x, &y);
    at(-1600, -2000, &x1, &y1);
    bn_hold(NK_KEY_CTRL, 1); /* Control: do not snap */
    bn_hold(NK_KEY_CTRL, 0);
    bn_drag(x, y, x1, y1);
    CHECK(sbx_dist_ft(named(SBX_TAXIWAY, "B3")->pt[1], named(SBX_TAXIWAY, "K")->pt[0]) < 1.0);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(same(doc(), &first));
    /* a box with Shift around the stands of one row */
    bn_chord(GK_ESC, 0);
    bn_chord(GK_ESC, 0);
    CHECK(model()->now.nsel == 0);
    bn_hold(NK_KEY_SHIFT, 1);
    {
        size_t i;
        double lo_e = 1e9, hi_e = -1e9;
        for (i = 0; i < doc()->ns; i++)
            if (doc()->s[i].kind == SBX_PARKING && doc()->s[i].name[0] == '2') {
                sbx_pt m = desk_at(0, 0);
                double e = (doc()->s[i].pt[0].lon - m.lon) * cos(m.lat * 3.14159265358979 / 180.0) * 60.0 * SBV_FT_PER_NM;
                lo_e = e < lo_e ? e : lo_e;
                hi_e = e > hi_e ? e : hi_e;
            }
        at(lo_e - 150.0, 800, &x, &y);
        at(hi_e + 150.0, -1500, &x1, &y1);
    }
    bn_drag(x, y, x1, y1);
    bn_hold(NK_KEY_SHIFT, 0);
    CHECK(ape_selected_whole(model()) == 9);
    shot("hand-box");
    fill(T(gui_airport_stand_airlines), "EIN,RYR");
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(named(SBX_PARKING, "205")->airlines, "EIN,RYR") == 0);
    CHECK(bn_click_on(T(gui_airport_stand_number_letters)));
    bn_type("N");
    bn_key(NK_KEY_TAB);
    bn_type("10");
    CHECK(bn_click_on(T(gui_airport_stand_number)));
    CHECK(named(SBX_PARKING, "N10") != NULL && named(SBX_PARKING, "N18") != NULL);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(named(SBX_PARKING, "N10") == NULL && named(SBX_PARKING, "201") != NULL);
    n = doc()->ns;
    bn_key(NK_KEY_DEL);
    CHECK(doc()->ns == n - 9u);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(doc()->ns == n);
    /* the menu of the right button */
    at(2600, 300, &x, &y);
    bn_move(x, y);
    bn_press(NK_BUTTON_RIGHT, 1);
    bn_press(NK_BUTTON_RIGHT, 0);
    bn_frames(0);
    CHECK(bn_sees(T(gui_airport_menu_reverse)));
    shot("hand-menu");
    was = named(SBX_TAXIWAY, "L")->pt[0];
    CHECK(bn_click_on(T(gui_airport_menu_reverse)));
    q = named(SBX_TAXIWAY, "L");
    CHECK(sbx_dist_ft(was, q->pt[q->npt - 1u]) < 1.0);
    /* a slow machine: keys come and go between two frames, and none is lost */
    bn_chord(GK_ESC, 0);
    click_at(2600, 300);
    bn_frame_s(0.4);
    was = named(SBX_TAXIWAY, "L")->pt[1];
    bn_key(NK_KEY_UP);
    bn_key(NK_KEY_UP);
    CHECK(fabs(sbx_dist_ft(was, named(SBX_TAXIWAY, "L")->pt[1]) - 2.0) < 0.05);
    n = doc()->ns;
    bn_key(NK_KEY_DEL);
    CHECK(doc()->ns == n - 1u);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(doc()->ns == n);
    bn_frame_s(1.0 / 60.0);
    /* text on its way is not a tool's key */
    fill(T(gui_airport_chosen_width), "8");
    CHECK(model()->tool == APE_T_SELECT);
    sbx_apt_free(&first);
    bn_close();
}

/* Unsaved work: another file, closing, and a crash. */
static void unsaved(void)
{
    char z[600];
    conf(z, sizeof z);
    bn_open(1000, 700, 1.0f, z);
    sbw_go(bn_w, SBW_AIRPORT);
    bn_frames(3);
    eizz();
    CHECK(bn_click_on(T(gui_airport_panel_airport)) && doc()->ns > 0);
    fill(T(gui_airport_head_name), "Not saved");
    bn_key(NK_KEY_ENTER);
    CHECK(ape_dirty(model()));
    eizz(); /* another one comes */
    CHECK(bn_sees(T(gui_edit_save_cancel)));
    CHECK(strcmp(doc()->name, "Not saved") == 0);
    shot("unsaved-open");
    bn_chord(GK_ESC, 0);
    CHECK(!bn_sees(T(gui_edit_save_cancel)) && strcmp(doc()->name, "Not saved") == 0);
    sbw_close(bn_w);
    bn_frames(3);
    CHECK(sbw_closed(bn_w) == 0);
    shot("unsaved-close");
    bn_chord(GK_ESC, 0);
    bn_frames(3);
    CHECK(sbw_closed(bn_w) == 0);
    fill(T(gui_airport_head_name), "Still typing");
    bn_wait(8.0); /* long enough for the copy, though the field is still open */
    bn_close();   /* without asking: as if the power went */
    bn_open(1000, 700, 1.0f, z);
    sbw_go(bn_w, SBW_AIRPORT);
    bn_frames(5);
    shot("unsaved-back");
    CHECK(bn_click_on(T(gui_edit_left_back)));
    bn_wait(0.3);
    CHECK(strcmp(doc()->name, "Not saved") == 0 || strcmp(doc()->name, "Still typing") == 0);
    CHECK(ape_dirty(model()));
    CHECK(doc()->ns == desk_apt(1)->ns);
    bn_close();
}

/* The library: open from it, save back to it, close, and into the session. */
static void library(void)
{
    buf b;
    size_t n;
    const char *z;
    bn_open(1360, 860, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(3);
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_airport_write(desk_apt(1), &b) == 0);
    desk_shelve(V2_SBX_F_AIRPORT, "EIZZ", b.p, b.len);
    buf_free(&b);
    bn_frames(3);
    sbw_go(bn_w, SBW_AIRPORT);
    bn_frames(3);
    shot("library-begin");
    CHECK(bn_click_on(T(gui_airport_begin_server)));
    CHECK(bn_sees("EICK"));
    shot("library-menu");
    CHECK(bn_click_on("EIZZ"));
    bn_wait(0.5);
    CHECK(doc()->ns == desk_apt(1)->ns && !ape_dirty(model()));
    CHECK(bn_click_on(T(gui_airport_panel_airport)));
    CHECK(bn_click_on("Made-up International"));
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("Changed here");
    bn_chord('S', GK_MOD_CMD); /* back to where it is from, with what is still being typed */
    bn_wait(0.5);
    CHECK(strcmp(desk_last(), "(put) airport EIZZ") == 0);
    CHECK(!ape_dirty(model()));
    z = desk_shelf(V2_SBX_F_AIRPORT, "EIZZ", &n);
    CHECK(z != NULL && slice_find(slice_make(z, n), "Changed here"));
    /* the server says no: it is still unsaved, and says why */
    CHECK(bn_click_on("Changed here"));
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("Again");
    desk_refuse("(put)", "The library is full.");
    CHECK(bn_click_on(T(gui_edit_bar_save)));
    bn_wait(0.5);
    CHECK(ape_dirty(model()) && bn_sees("The library is full."));
    shot("library-refused");
    /* closing: Save, and it closes once the server has it */
    sbw_close(bn_w);
    bn_wait(0.5);
    CHECK(!sbw_closed(bn_w));
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(sbw_closed(bn_w));
    z = desk_shelf(V2_SBX_F_AIRPORT, "EIZZ", &n);
    CHECK(z != NULL && slice_find(slice_make(z, n), "Again"));
    bn_close();
    /* into the session in one step, under a name of its own */
    bn_open(1360, 860, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(3);
    sbw_go(bn_w, SBW_AIRPORT);
    bn_frames(3);
    eizz();
    CHECK(bn_click_on(T(gui_edit_bar_file)));
    shot("file-menu");
    CHECK(bn_click_on(T(gui_edit_menu_use)));
    bn_wait(0.5);
    CHECK(bn_sees(T(gui_edit_server_replace_title)) == 0); /* it is from there */
    CHECK(strcmp(desk_line(-2), "(put) airport EIZZ") == 0 && strcmp(desk_last(), "airport EIZZ") == 0);
    CHECK(sbw_tab_shown(bn_w) == SBW_CONTROL);
    bn_close();
}

/* The bytes of a file of this test. */
static void bytes_of(const char *name, buf *b)
{
    char z[600];
    snprintf(z, sizeof z, "%s/%s", dir, name);
    buf_init(b, SBX_FILE_MAX);
    CHECK(gft_read(z, SBX_FILE_MAX, b) == 0);
}

/* Is there a file of that name, and are these its bytes? */
static int still(const char *name, const buf *was)
{
    buf b;
    int rc;
    bytes_of(name, &b);
    rc = b.len == was->len && memcmp(b.p, was->p, b.len) == 0;
    buf_free(&b);
    return rc;
}

/* Has the server's file the airport with this name? */
static int on_server(const char *file, const char *name)
{
    size_t n = 0;
    const char *z = desk_shelf(V2_SBX_F_AIRPORT, file, &n);
    return z != NULL && slice_find(slice_make(z, n), name);
}

/* Connected, Save puts everything on the server, also what is new or came from this computer. A file is written by "Save as a
 * file", and by Save when there is no server. */
static void where_save_goes(void)
{
    char z[600];
    buf was, b;
    sbx_apt a;
    int sent, i;
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_airport_write(desk_apt(1), &b) == 0);
    snprintf(z, sizeof z, "%s/mine.airport.json", dir);
    {
        FILE *f = fopen(z, "wb");
        CHECK(f != NULL && fwrite(b.p, 1, b.len, f) == b.len);
        if (f != NULL)
            fclose(f);
    }
    buf_free(&b);
    bytes_of("mine.airport.json", &was);
    bn_open(1360, 860, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(3);
    bn_frames(3);
    /* a new one */
    sbw_go(bn_w, SBW_AIRPORT);
    bn_frames(3);
    fill(T(gui_airport_begin_draw), "");
    {
        bn_text t;
        CHECK(bn_find("EIDW", 1, 0, &t));
        bn_click(t.r.x + 4.0f, t.r.y + 4.0f);
        bn_key(NK_KEY_TEXT_SELECT_ALL);
        bn_type("EIYY");
        bn_key(NK_KEY_TAB);
        bn_key(NK_KEY_TEXT_SELECT_ALL);
        bn_type("53.42 -6.27");
        bn_key(NK_KEY_ENTER);
    }
    CHECK(bn_click_on(T(gui_airport_begin_draw_begin)));
    CHECK(bn_click_on(T(gui_airport_panel_airport)));
    fill(T(gui_airport_head_name), "Brand new");
    sent = desk_sent();
    CHECK(bn_click_on(T(gui_edit_bar_save)));
    bn_wait(0.5);
    CHECK(!sbw_modal(bn_w) && desk_sent() == sent + 1 && strcmp(desk_last(), "(put) airport EIYY") == 0);
    CHECK(on_server("EIYY", "Brand new") && !ape_dirty(model()) && bn_says(TEXT(T(gui_edit_server_saved), "EIYY")));
    /* one of this computer, twice: also the second time without a question, and its file stays as it was */
    sbw_drop(bn_w, z);
    bn_wait(0.5);
    CHECK(doc()->ns == desk_apt(1)->ns);
    CHECK(bn_click_on(T(gui_edit_bar_file)));
    CHECK(bn_count(T(gui_edit_menu_save_server)) == 1 && bn_count(T(gui_edit_menu_save)) == 1); /* the button is still called Save */
    bn_chord(GK_ESC, 0);
    CHECK(bn_click_on(T(gui_airport_panel_airport)));
    for (i = 0; i < 2; i++) {
        fill(T(gui_airport_head_name), i ? "Second change" : "First change");
        sent = desk_sent();
        bn_chord('S', GK_MOD_CMD);
        bn_wait(0.5);
        CHECK(!sbw_modal(bn_w) && desk_sent() == sent + 1 && strcmp(desk_last(), "(put) airport mine") == 0);
        CHECK(on_server("mine", i ? "Second change" : "First change") && !ape_dirty(model()));
        CHECK(still("mine.airport.json", &was));
    }
    /* as a file: nothing is sent */
    fill(T(gui_airport_head_name), "In a file");
    sent = desk_sent();
    bn_chord('S', GK_MOD_CMD | GK_MOD_SHIFT);
    bn_frames(3);
    CHECK(sbw_modal(bn_w) && bn_sees(T(gui_edit_save_title_airport)));
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    snprintf(z, sizeof z, "%s/beside", dir);
    bn_type(z);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(read_file("beside.airport.json", &a) == 0 && strcmp(a.name, "In a file") == 0);
    sbx_apt_free(&a);
    CHECK(desk_sent() == sent && on_server("mine", "Second change") && still("mine.airport.json", &was));
    bn_close();
    /* without a server it goes into the file that it is from */
    bn_open(1360, 860, 1.0f, "");
    snprintf(z, sizeof z, "%s/mine.airport.json", dir);
    sbw_drop(bn_w, z);
    bn_wait(0.5);
    CHECK(bn_click_on(T(gui_airport_panel_airport)));
    fill(T(gui_airport_head_name), "Here");
    CHECK(bn_click_on(T(gui_edit_bar_save)));
    bn_wait(0.5);
    CHECK(!sbw_modal(bn_w) && !ape_dirty(model()) && !still("mine.airport.json", &was));
    CHECK(read_file("mine.airport.json", &a) == 0 && strcmp(a.name, "Here") == 0);
    sbx_apt_free(&a);
    buf_free(&was);
    bn_close();
}

/* An airport with something that cannot be read says so when it opens. */
static void what_is_told(void)
{
    static const char APT[] = "icao=EIZZ\r\n\r\n[TAXIWAY Q]\r\n53.41 -6.27\r\nhere and there\r\n53.42 -6.28\r\n";
    char z[600];
    FILE *f;
    bn_open(1360, 860, 1.0f, "");
    snprintf(z, sizeof z, "%s/odd.apt", dir);
    f = fopen(z, "wb");
    CHECK(f != NULL);
    if (f != NULL) {
        CHECK(fwrite(APT, 1, sizeof APT - 1u, f) == sizeof APT - 1u);
        fclose(f);
    }
    sbw_drop(bn_w, z);
    bn_wait(0.5);
    CHECK(named(SBX_TAXIWAY, "Q") != NULL);
    CHECK(bn_says(TEXT(T(gui_edit_open_not_read), "odd.apt", "%s5%s")));
    shot("told");
    bn_close();
}

/* The file dialog, and what TWRTrainer's format loses. */
static void files(void)
{
    char z[600];
    buf b;
    sbx_apt a;
    sbx_apt was;
    conf(z, sizeof z);
    bn_open(1000, 700, 1.0f, z);
    sbw_go(bn_w, SBW_AIRPORT);
    bn_frames(3);
    if (bn_sees(T(gui_edit_left_drop))) {
        CHECK(bn_click_on(T(gui_edit_left_drop)));
        bn_wait(0.5);
        bn_key(NK_KEY_ENTER);
        bn_frames(3);
    }
    CHECK(!bn_sees(T(gui_edit_left_back)));
    eizz();
    sbx_apt_init(&was);
    CHECK(sbx_apt_copy(&was, doc()) == 0);
    CHECK(bn_click_on(T(gui_edit_bar_file)));
    CHECK(bn_click_on(T(gui_edit_menu_export)));
    CHECK(bn_says(T(gui_edit_export_text_end)));
    bn_wait(0.5);
    shot("export-lost");
    bn_key(NK_KEY_ENTER);
    bn_frames(3);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    snprintf(z, sizeof z, "%s/old", dir);
    bn_type(z);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.3);
    CHECK(same(doc(), &was));
    CHECK(read_file("old.apt", &a) == 0 && a.ns == was.ns && a.nring == 0);
    sbx_apt_free(&a);
    /* open that one with the dialog: saving it makes a new file beside it */
    bn_chord('O', GK_MOD_CMD);
    bn_frames(3);
    others_text = 1; /* TWRTrainer's airlines are more than the field shows */
    snprintf(z, sizeof z, "%s/old.apt", dir);
    bn_type(z);
    shot("open-dialog");
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(doc()->nring == 0 && doc()->ns == was.ns);
    CHECK(bn_sees("old.apt"));
    buf_init(&b, SBX_FILE_MAX);
    CHECK(gft_read(z, SBX_FILE_MAX, &b) == 0);
    bn_click_on(T(gui_airport_panel_airport));
    fill(T(gui_airport_head_name), "New name");
    bn_chord('S', GK_MOD_CMD);
    bn_frames(3);
    shot("saved-beside");
    CHECK(bn_sees(T(gui_edit_save_title_airport)) && bn_sees("EIYY.airport.json")); /* never over the .apt */
    bn_wait(0.5);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.3);
    CHECK(bn_sees("old.airport.json"));
    CHECK(read_file("old.airport.json", &a) == 0 && strcmp(a.name, "New name") == 0);
    sbx_apt_free(&a);
    {
        buf c;
        buf_init(&c, SBX_FILE_MAX);
        CHECK(gft_read(z, SBX_FILE_MAX, &c) == 0 && c.len == b.len && memcmp(c.p, b.p, b.len) == 0);
        buf_free(&c);
    }
    others_text = 0;
    buf_free(&b);
    sbx_apt_free(&was);
    bn_close();
}

/* Leave out the points of a section of an .apt between its first and its last. */
static void thin_out(buf *b, const char *section)
{
    char *p = b->p, *end = b->p + b->len, *from, *to, *line;
    size_t n = strlen(section);
    while (p + n < end && memcmp(p, section, n) != 0)
        p++;
    CHECK(p + n < end);
    if (p + n >= end)
        return;
    from = memchr(p + n, '\n', (size_t)(end - p) - n); /* the first point */
    from = from != NULL ? memchr(from + 1, '\n', (size_t)(end - from) - 1u) : NULL;
    CHECK(from != NULL);
    if (from == NULL)
        return;
    for (to = line = ++from; line < end && *line != '\r' && *line != '\n';) {
        to = line; /* the last one so far */
        while (line < end && *line++ != '\n')
            ;
    }
    memmove(from, to, (size_t)(end - to));
    b->len -= (size_t)(to - from);
}

/* The list of problems: a click shows where, a button repairs. */
static void problems(void)
{
    char z[200];
    buf b;
    size_t before;
    sbx_apt a;
    sbx_apt_init(&a);
    CHECK(sbx_apt_copy(&a, desk_apt(1)) == 0);
    a.magvar = -3.0; /* the wrong way round */
    for (before = 0; before < a.ns; before++)
        if (strcmp(a.s[before].name2, "01") == 0)
            gw_copy(a.s[before].name2, sizeof a.s[before].name2, "1"); /* as this format wants it */
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_apt_write(&a, &b, NULL) == 0);
    sbx_apt_free(&a);
    thin_out(&b, "[TAXIWAY A]"); /* no points where the others meet it: only an .apt can be so */
    bn_open(1000, 700, 1.0f, "");
    sbw_go(bn_w, SBW_AIRPORT);
    bn_frames(3);
    sbw_open_text(bn_w, SBW_AIRPORT, "EIZZ.apt", buf_slice(&b));
    buf_free(&b);
    bn_wait(0.5);
    CHECK(bn_click_on(T(gui_airport_panel_problems)));
    bn_frames(3);
    before = model()->issues.n;
    CHECK(before > 0);
    shot("problems-1");
    { /* one row for all of a kind, which opens, and a button for them all that leaves the others alone */
        int crossings = 0, others = 0, after = 0;
        size_t i;
        bn_text t;
        for (i = 0; i < model()->issues.n; i++) {
            crossings += model()->issues.v[i].code == SBX_I_CROSSING;
            others += model()->issues.v[i].code != SBX_I_CROSSING;
        }
        CHECK(crossings >= 3 && others > 0);
        text_snprintf(z, sizeof z, TN(gui_edit_problems_many_crossing, crossings), crossings);
        CHECK(bn_find(z, 1, 0, &t));
        CHECK(bn_count(T(gui_airport_fix_connect)) == 0);
        CHECK(bn_click_on(z));
        bn_frames(3);
        CHECK(bn_count(T(gui_airport_fix_connect)) > 0);
        shot("problems-open");
        CHECK(bn_click_on(z));
        bn_frames(3);
        CHECK(bn_count(T(gui_airport_fix_connect)) == 0);
        CHECK(bn_click_on(T(gui_edit_problems_fix_connect)));
        bn_wait(0.5);
        for (i = 0; i < model()->issues.n; i++)
            after += model()->issues.v[i].code == SBX_I_CROSSING;
        CHECK(after == 0 && doc()->magvar == -3.0 && model()->npast == 1);
        bn_key(NK_KEY_TEXT_UNDO);
        bn_wait(0.5);
    }
    CHECK(bn_click_on(T(gui_edit_problems_fix_all)));
    bn_wait(0.5);
    CHECK(model()->issues.n < before);
    CHECK(model()->npast == 1); /* one step */
    shot("problems-2");
    bn_key(NK_KEY_TEXT_UNDO);
    bn_wait(0.5);
    CHECK(model()->issues.n == before);
    bn_close();
}

static void click_on(sbx_kind k, const char *name)
{
    const sbx_surface *q = named(k, name);
    double x, y, x1, y1;
    const sbc *c = sbx_apt_map(sbw_tab_state(bn_w, SBW_AIRPORT));
    CHECK(q != NULL);
    if (q == NULL)
        return;
    sbv_screen(sbc_view(c), sbc_xy(c, q->pt[0]), &x, &y);
    sbv_screen(sbc_view(c), sbc_xy(c, q->pt[q->npt > 1 ? 1 : 0]), &x1, &y1);
    bn_click((float)(x + 0.35 * (x1 - x)), (float)(y + 0.35 * (y1 - y)));
    bn_wait(0.6);
    CHECK(ape_touched(model(), (int)(named(k, name) - doc()->s)) != 0);
    if (!ape_touched(model(), (int)(named(k, name) - doc()->s)))
        fprintf(stderr, "  %s was not chosen by a click at %.0f,%.0f in %.0f x %.0f\n", name, x, y, sbc_view(c)->w, sbc_view(c)->h);
}

/* Every panel and every tool at every size and scale a window can have: no label is cut or ends in dots. */
static void pictures(void)
{
    static const struct {
        int w, h;
        float scale;
        const char *name;
    } SIZES[] = {{1360, 860, 1.0f, "1360"}, {1000, 700, 1.0f, "1000"}, {1000, 700, 2.0f, "1000x2"}, {900, 560, 1.0f, "900"},
                 {900, 560, 1.25f, "900x1.25"}, {900, 560, 1.5f, "900x1.5"}, {900, 560, 1.75f, "900x1.75"}, {1099, 600, 1.0f, "1099"},
                 {2400, 1300, 1.0f, "2400"}};
    static const char *const PANEL[] = {"Airport", "List", "Problems", "Chosen"}; /* in the names of the pictures */
    const char *const panel[] = {T(gui_airport_panel_airport), T(gui_airport_panel_list), T(gui_airport_panel_problems), T(gui_airport_panel_chosen)};
    static const struct {
        sbx_kind kind;
        const char *name;
    } CHOOSE[] = {{SBX_RUNWAY, "10L"}, {SBX_TAXIWAY, "K"}, {SBX_PARKING, "205"}, {SBX_HOLD, ""}};
    size_t i, k;
    for (i = 0; i < sizeof SIZES / sizeof SIZES[0]; i++) {
        char z[80];
        bn_open(SIZES[i].w, SIZES[i].h, SIZES[i].scale, "");
        sbw_go(bn_w, SBW_AIRPORT);
        bn_frames(3);
        snprintf(z, sizeof z, "%s-0-begin", SIZES[i].name);
        shot(z);
        eizz();
        for (k = 0; k < 4; k++) {
            int down;
            bn_click_on(panel[k]);
            bn_frames(3);
            snprintf(z, sizeof z, "%s-1-%s", SIZES[i].name, PANEL[k]);
            shot(z);
            bn_move((float)SIZES[i].w - 100.0f, (float)SIZES[i].h - 100.0f);
            for (down = 0; down < 8; down++) { /* what is further down as well */
                bn_wheel(-4.0f);
                bn_frames(2);
                CHECK(bn_cut_text() == 0 && bn_dots() == 0);
            }
        }
        for (k = 0; k < 4; k++) {
            const char *name = CHOOSE[k].name;
            size_t j;
            for (j = 0; j < doc()->ns && name[0] == '\0'; j++)
                if (doc()->s[j].kind == CHOOSE[k].kind)
                    name = doc()->s[j].name;
            if (name[0] == '\0')
                continue;
            click_on(CHOOSE[k].kind, name);
            snprintf(z, sizeof z, "%s-2-chosen-%u", SIZES[i].name, (unsigned)CHOOSE[k].kind);
            shot(z);
            if (k == 2) {
                bn_hold(NK_KEY_SHIFT, 1);
                click_on(SBX_PARKING, "105");
                bn_hold(NK_KEY_SHIFT, 0);
                snprintf(z, sizeof z, "%s-2-chosen-two", SIZES[i].name);
                shot(z);
            }
        }
        for (k = 0; k < 6; k++) {
            static const char *const TOOL[] = {"t", "r", "p", "h", "w", "v"};
            bn_type(TOOL[k]);
            snprintf(z, sizeof z, "%s-3-tool-%s", SIZES[i].name, TOOL[k]);
            shot(z);
        }
        bn_click_on(T(gui_edit_bar_file));
        snprintf(z, sizeof z, "%s-4-file", SIZES[i].name);
        shot(z);
        bn_close();
    }
}

/* Names longer than their place are cut with an ellipsis, nowhere without. */
static void long_names(void)
{
    buf b;
    sbx_apt a;
    size_t i;
    sbx_apt_init(&a);
    CHECK(sbx_apt_copy(&a, desk_apt(1)) == 0);
    memset(a.name, 'W', sizeof a.name - 1u);
    a.name[sizeof a.name - 1u] = '\0';
    for (i = 0; i < a.ns; i++)
        if (a.s[i].kind == SBX_PARKING) {
            gw_copy(a.s[i].name, sizeof a.s[i].name, i % 2 ? "WWWWWWWWWWWWWWW" : a.s[i].name);
            memset(a.s[i].airlines, 'W', sizeof a.s[i].airlines - 1u);
            a.s[i].airlines[3] = ',';
            a.s[i].airlines[sizeof a.s[i].airlines - 1u] = '\0';
            break;
        }
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_airport_write(&a, &b) == 0);
    sbx_apt_free(&a);
    bn_open(900, 560, 1.0f, "");
    others_text = 1;
    sbw_go(bn_w, SBW_AIRPORT);
    bn_frames(3);
    sbw_open_text(bn_w, SBW_AIRPORT, "An airport with a name that is much longer than there is any room for in the bar at the top.airport.json", buf_slice(&b));
    buf_free(&b);
    bn_wait(0.5);
    CHECK(bn_dots() > 0);
    CHECK(bn_says(TEXT(T(gui_edit_open_changed), "An airport with a name t\xe2\x80\xa6 top.airport.json", "%s")));
    CHECK(bn_click_on(T(gui_airport_panel_airport)));
    bn_frames(3);
    shot("long-names");
    CHECK(bn_click_on(T(gui_airport_panel_list)));
    bn_frames(3);
    shot("long-list");
    others_text = 0;
    bn_close();
}

/* Every .apt and .airport.json of a directory (OPENFSD_SWEATBOX_CORPUS; not in
 * the repository): opens, nothing is cut off, dragging keeps up, undo leads back. */
static void corpus_file(void *ud, const char *name, int is_dir, uint64_t size, int64_t mtime)
{
    const char *from = ud;
    char z[900];
    buf b;
    sbx_apt was;
    size_t i;
    clock_t t0;
    double ms;
    float x, y;
    (void)size, (void)mtime;
    snprintf(z, sizeof z, "%s/%s", from, name);
    if (is_dir) {
        if (name[0] != '.')
            corpus_dir(z);
        return;
    }
    if (fl_ext(name, SBW_EXT_AIRPORT) == 0)
        return;
    buf_init(&b, SBX_FILE_MAX);
    if (gft_read(z, SBX_FILE_MAX, &b) != 0) {
        CHECK(0);
        buf_free(&b);
        return;
    }
    bn_open(1360, 860, 1.0f, "");
    sbw_go(bn_w, SBW_AIRPORT);
    bn_frames(2);
    sbw_open_text(bn_w, SBW_AIRPORT, name, buf_slice(&b));
    buf_free(&b);
    bn_wait(0.5);
    CHECK(doc()->ns > 0);
    if (doc()->ns == 0) {
        bn_close();
        return;
    }
    sbx_apt_init(&was);
    CHECK(sbx_apt_copy(&was, doc()) == 0);
    snprintf(z, sizeof z, "corpus-%s", name);
    shot(z);
    bn_click_on(T(gui_airport_panel_problems));
    bn_frames(3);
    snprintf(z, sizeof z, "corpus-%s-problems", name);
    shot(z);
    bn_click_on(T(gui_airport_panel_list));
    bn_frames(3);
    CHECK(bn_cut_text() == 0);
    for (i = 0; i < doc()->ns && doc()->s[i].kind != SBX_TAXIWAY; i++)
        ;
    if (i < doc()->ns) { /* a point of its first taxiway over all of the map */
        const sbc *c = sbx_apt_map(sbw_tab_state(bn_w, SBW_AIRPORT));
        double px, py;
        int k;
        sbv_screen(sbc_view(c), sbc_xy(c, doc()->s[i].pt[0]), &px, &py);
        x = (float)px;
        y = (float)py;
        bn_move(x, y);
        bn_press(NK_BUTTON_LEFT, 1);
        bn_frames(2);
        t0 = clock();
        for (k = 0; k < 120; k++) {
            bn_move(400.0f + 3.0f * (float)k, 300.0f + 2.0f * (float)k);
            bn_frames(1);
        }
        ms = (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC / 120.0;
        bn_press(NK_BUTTON_LEFT, 0);
        bn_frames(0);
        printf("%s: %zu surfaces, %zu problems, %.2f ms a frame while dragging\n", name, doc()->ns, model()->issues.n, ms);
        CHECK(ms < 8.0);
    }
    for (i = 0; i < 200 && model()->npast > 0; i++)
        bn_key(NK_KEY_TEXT_UNDO);
    CHECK(same(doc(), &was));
    sbx_apt_free(&was);
    bn_close();
}

static void corpus_dir(const char *path)
{
    char z[900];
    snprintf(z, sizeof z, "%s", path);
    others_text = 1;
    (void)plat_list(z, corpus_file, z);
    others_text = 0;
}

void airport_tab(const char *to)
{
    const char *tmp = getenv("TMPDIR");
    shots = to;
    snprintf(dir, sizeof dir, "%s/sbxui-%ld", tmp != NULL && tmp[0] ? tmp : "/tmp", (long)getpid());
    (void)plat_remove_tree(dir);
    CHECK(plat_mkdir(dir) == 0);
    CHECK(setenv("HOME", dir, 1) == 0); /* nothing of these tests goes to the user's own */
    pictures();
    from_nothing();
    panel_fields();
    by_hand();
    unsaved();
    library();
    where_save_goes();
    files();
    what_is_told();
    problems();
    long_names();
    if (getenv("OPENFSD_SWEATBOX_CORPUS") != NULL)
        corpus_dir(getenv("OPENFSD_SWEATBOX_CORPUS"));
    (void)plat_remove_tree(dir);
}
