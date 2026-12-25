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

static const char *shots;
static char dir[400];

static void corpus_dir(const char *path);

static void shot(const char *name)
{
    char z[600];
    CHECK(bn_cut_text() == 0);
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

static void conf(char *out, size_t cap) { snprintf(out, cap, "%s/sweatbox.conf", dir); }

/* ---- the workflows -------------------------------------------------------------------------- */

/* An airport drawn from nothing, saved, and read again. */
static void from_nothing(void)
{
    char z[600];
    float x, y;
    sbx_apt a;
    const sbx_surface *q;
    size_t n;
    conf(z, sizeof z);
    bn_open(1360, 860, 1.0f, z);
    sbw_go(bn_w, SBW_AIRPORT);
    bn_frames(3);
    fill("Nothing: draw it", ""); /* only brings the mouse there */
    {
        bn_text t;
        CHECK(bn_find("EIDW", 1, 0, &t));
        bn_click(t.r.x + 4.0f, t.r.y + 4.0f);
        bn_type("EIYY");
        bn_key(NK_KEY_TAB);
        bn_type("nowhere");
        bn_key(NK_KEY_ENTER);
        CHECK(bn_sees("Latitude and longitude"));
        shot("new-refused");
        bn_key(NK_KEY_TEXT_SELECT_ALL);
        bn_type("53.42 -6.27");
        bn_key(NK_KEY_ENTER);
        CHECK(!bn_sees("Latitude and longitude"));
    }
    CHECK(bn_click_on("Begin"));
    CHECK(strcmp(doc()->icao, "EIYY") == 0);
    CHECK(model()->tool == APE_T_RUNWAY);
    shot("new-1-empty");
    click_at(-3000, 800);
    at(3000, 800, &x, &y);
    bn_move(x, y);
    bn_frames(3);
    shot("new-2-runway");
    CHECK(bn_sees("ft at 090\xc2\xb0 true"));
    click_at(3000, 800);
    CHECK(doc()->ns == 1 && doc()->s[0].kind == SBX_RUNWAY);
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
    CHECK(bn_sees("meets 9"));
    shot("new-3-taxiway");
    bn_click(x + 3.0f, y + 2.0f);
    bn_key(NK_KEY_ENTER);
    q = named(SBX_TAXIWAY, "A");
    CHECK(q != NULL && q->npt == 4);
    CHECK(q != NULL && sbx_dist_ft(q->pt[3], doc()->s[0].pt[1]) < 1.0);
    click_at(0, 800);
    click_at(0, -200);
    CHECK(bn_click_on("Done"));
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
    CHECK(bn_sees("Taxiway A"));
    shot("panel-taxiway");
    fill("Name", "B");
    bn_key(NK_KEY_ENTER);
    CHECK(named(SBX_TAXIWAY, "A") == NULL); /* now a part of B */
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(named(SBX_TAXIWAY, "A") != NULL);
    fill("Name", "10L");
    bn_key(NK_KEY_ENTER);
    CHECK(named(SBX_TAXIWAY, "A") != NULL);
    shot("panel-refused");
    bn_chord(GK_ESC, 0);
    fill("Width, ft", "75");
    bn_click(700.0f, 800.0f); /* what is typed is kept when the mouse goes elsewhere */
    CHECK(named(SBX_TAXIWAY, "A") != NULL && named(SBX_TAXIWAY, "A")->width_ft == 75.0);
    click_at(0, 2600);
    CHECK(bn_sees("Runway 10L/28R"));
    shot("panel-runway");
    fill("Threshold 28R", "500");
    bn_key(NK_KEY_TAB);
    CHECK(named(SBX_RUNWAY, "10L")->displaced_ft[1] == 500.0);
    CHECK(bn_click_on("Left"));
    CHECK(named(SBX_RUNWAY, "10L")->turnoff != 0);
    bn_key(NK_KEY_TEXT_UNDO);
    bn_key(NK_KEY_TEXT_UNDO);
    CHECK(named(SBX_RUNWAY, "10L")->displaced_ft[1] == desk_apt(1)->s[0].displaced_ft[1]);
    /* the airport itself */
    CHECK(bn_click_on("Airport"));
    fill("Name", "Test field");
    fill("Variation", "2.5E");
    fill("Code", "EIXX");
    bn_key(NK_KEY_ENTER);
    bn_frames(3);
    CHECK(strcmp(doc()->name, "Test field") == 0);
    CHECK(fabs(doc()->magvar + 2.5) < 1e-9);
    CHECK(strcmp(doc()->icao, "EIXX") == 0);
    {
        const sbv_view *v = sbc_view(sbx_apt_map(sbw_tab_state(bn_w, SBW_AIRPORT)));
        double ppf = v->ppf, cx = v->cx, cy = v->cy;
        fill("Code", "KXYZ");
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
    fill("Airlines", "EIN,RYR");
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(named(SBX_PARKING, "205")->airlines, "EIN,RYR") == 0);
    CHECK(bn_click_on("Letters"));
    bn_type("N");
    bn_key(NK_KEY_TAB);
    bn_type("10");
    CHECK(bn_click_on("Number"));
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
    CHECK(bn_sees("Turn its direction around"));
    shot("hand-menu");
    was = named(SBX_TAXIWAY, "L")->pt[0];
    CHECK(bn_click_on("Turn its direction around"));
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
    fill("Width, ft", "8");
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
    CHECK(bn_click_on("Airport") && doc()->ns > 0);
    fill("Name", "Not saved");
    bn_key(NK_KEY_ENTER);
    CHECK(ape_dirty(model()));
    eizz(); /* another one comes */
    CHECK(bn_sees("Cancel"));
    CHECK(strcmp(doc()->name, "Not saved") == 0);
    shot("unsaved-open");
    bn_chord(GK_ESC, 0);
    CHECK(!bn_sees("Cancel") && strcmp(doc()->name, "Not saved") == 0);
    sbw_close(bn_w);
    bn_frames(3);
    CHECK(sbw_closed(bn_w) == 0);
    shot("unsaved-close");
    bn_chord(GK_ESC, 0);
    bn_frames(3);
    CHECK(sbw_closed(bn_w) == 0);
    fill("Name", "Still typing");
    bn_wait(8.0); /* long enough for the copy, though the field is still open */
    bn_close();   /* without asking: as if the power went */
    bn_open(1000, 700, 1.0f, z);
    sbw_go(bn_w, SBW_AIRPORT);
    bn_frames(5);
    shot("unsaved-back");
    CHECK(bn_click_on("Bring it back"));
    bn_wait(0.3);
    CHECK(strcmp(doc()->name, "Not saved") == 0 || strcmp(doc()->name, "Still typing") == 0);
    CHECK(ape_dirty(model()));
    CHECK(doc()->ns == desk_apt(1)->ns);
    bn_close();
}

/* All panels at several sizes and scales. */
static void pictures(void)
{
    static const struct {
        int w, h;
        float scale;
        const char *name;
    } SIZES[] = {{1360, 860, 1.0f, "1360"}, {1000, 700, 1.0f, "1000"}, {1000, 700, 2.0f, "1000x2"}, {900, 560, 1.0f, "900"}};
    static const char *const PANEL[] = {"Airport", "List", "Problems", "Chosen"};
    size_t i, k;
    for (i = 0; i < sizeof SIZES / sizeof SIZES[0]; i++) {
        char z[60];
        bn_open(SIZES[i].w, SIZES[i].h, SIZES[i].scale, "");
        sbw_go(bn_w, SBW_AIRPORT);
        bn_frames(3);
        snprintf(z, sizeof z, "%s-0-begin", SIZES[i].name);
        shot(z);
        eizz();
        snprintf(z, sizeof z, "%s-1-open", SIZES[i].name);
        shot(z);
        for (k = 0; k < 4; k++) {
            bn_click_on(PANEL[k]);
            bn_frames(3);
            snprintf(z, sizeof z, "%s-2-%s", SIZES[i].name, PANEL[k]);
            shot(z);
        }
        bn_close();
    }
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
    bn_click_on("Problems");
    bn_frames(3);
    snprintf(z, sizeof z, "corpus-%s-problems", name);
    shot(z);
    bn_click_on("List");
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
    (void)plat_list(z, corpus_file, z);
}

void airport_tab(const char *to)
{
    const char *tmp = getenv("TMPDIR");
    shots = to;
    snprintf(dir, sizeof dir, "%s/sbxui-%ld", tmp != NULL && tmp[0] ? tmp : "/tmp", (long)getpid());
    (void)plat_remove_tree(dir);
    CHECK(plat_mkdir(dir) == 0);
    pictures();
    from_nothing();
    panel_fields();
    by_hand();
    unsaved();
    if (getenv("OPENFSD_SWEATBOX_CORPUS") != NULL)
        corpus_dir(getenv("OPENFSD_SWEATBOX_CORPUS"));
    (void)plat_remove_tree(dir);
}
