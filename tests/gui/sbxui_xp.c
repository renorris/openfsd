/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* X-Plane's data in the airport builder, with a made-up apt.dat of our own
 * (tests/fixtures/sweatbox/made-up.apt.dat). SBXUI_ONLY=xp runs this alone;
 * with SBXUI_APTDAT=FILE it lists that file and takes airports of it instead. */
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
#include "sbxui.h"
#include "sweatbox/native.h"
#include "text/gui.h"

#define MADE_UP "tests/fixtures/sweatbox/made-up.apt.dat"
#define IN_12 "X-Plane 12/Global Scenery/Global Airports/Earth nav data"

static const char *shots;
static char made[400]; /* a text with its values put in */
#define TEXT(...) ((void)text_snprintf(made, sizeof made, __VA_ARGS__), made)
static char dir[400];

static const void *state(void) { return sbw_tab_state(bn_w, SBW_AIRPORT); }
static const ape *model(void) { return sbx_apt_model(state()); }

static const char *at(const char *name)
{
    static char z[4][700];
    static int i;
    i = (i + 1) % 4;
    snprintf(z[i], sizeof z[i], "%s/%s", dir, name);
    return z[i];
}

static void shot(const char *name)
{
    char z[700];
    CHECK(bn_cut_text() == 0);
    CHECK(sbx_apt_kit(state())->unsaid == 0);
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/xp-%s.png", shots, name);
    (void)bn_shot(z);
}

static void nap(void)
{
    struct timespec t = {0, 2000000};
    (void)nanosleep(&t, NULL);
}

/* The data is read beside the window, in real time: until the window says z, 6 s at most. */
static int until(const char *z)
{
    time_t end = time(NULL) + 6;
    while (!bn_says(z) && time(NULL) < end) {
        nap();
        bn_frames(1);
    }
    bn_frames(2);
    return bn_says(z);
}

static int unreadable(void)
{
    return bn_says(T(gui_xplane_why_airport_not_read)) || bn_says(T(gui_xplane_why_not_read)) || bn_says(T(gui_xplane_why_not_to_end));
}

/* ... and until the airport chosen is read. */
static int until_read(void)
{
    time_t end = time(NULL) + 6;
    do {
        nap();
        bn_frames(1);
    } while (!bn_says(T(gui_xplane_facts_in_file)) && !unreadable() && time(NULL) < end);
    nap();
    bn_frames(3);
    return bn_says(T(gui_xplane_facts_in_file));
}

static void write_to(const char *path, const char *p, size_t n, int times)
{
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL);
    for (; f != NULL && times > 0; times--)
        CHECK(fwrite(p, 1, n, f) == n);
    if (f != NULL)
        fclose(f);
}

static void made_up(buf *b)
{
    buf_init(b, 1u << 20);
    CHECK(gft_read(MADE_UP, 1u << 20, b) == 0);
}

/* The airport as the file has it, converted without the window. */
static int by_itself(const buf *b, const char *id, const aptdat_options *o, sbx_apt *a)
{
    aptdat_index *x = aptdat_index_new();
    aptdat_airport raw;
    sbx_issues notes;
    const aptdat_entry *e;
    int rc = -1;
    sbx_issues_init(&notes);
    sbx_apt_init(a);
    if (aptdat_index_feed(x, b->p, b->len) == 0 && aptdat_index_done(x) == 0 && (e = aptdat_index_find(x, id)) != NULL &&
        aptdat_parse(slice_make(b->p + e->off, (size_t)e->len), &raw) == 0) {
        rc = aptdat_convert(&raw, o, a, &notes);
        aptdat_free(&raw);
    }
    sbx_issues_free(&notes);
    aptdat_index_free(x);
    return rc;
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

static void find(const char *z)
{
    CHECK(bn_sees(T(gui_xplane_file_title)));
    bn_click(150.0f, 40.0f + 40.0f + 104.0f); /* the field is there from the start, whatever is under it */
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    if (z[0])
        bn_type(z);
    else
        bn_key(NK_KEY_BACKSPACE);
    bn_frames(2);
}

static void to_page(void)
{
    sbw_go(bn_w, SBW_AIRPORT);
    bn_wait(0.3);
    if (bn_sees(T(gui_edit_left_drop))) { /* of the case before */
        CHECK(bn_click_on(T(gui_edit_left_drop)));
        bn_wait(0.3);
        CHECK(bn_click_on(T(gui_edit_left_drop_yes)));
        bn_wait(0.3);
    }
    if (bn_sees(T(gui_airport_begin_xplane_find))) {
        CHECK(bn_click_on(T(gui_airport_begin_xplane_find)));
    } else {
        CHECK(bn_click_on(T(gui_edit_bar_file)));
        bn_frames(3);
        CHECK(bn_click_on(T(gui_xplane_menu)));
    }
    bn_wait(0.3);
}

static void open_eizz(void)
{
    buf b;
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_airport_write(desk_apt(1), &b) == 0);
    sbw_open_text(bn_w, SBW_AIRPORT, "EIZZ", buf_slice(&b));
    buf_free(&b);
    bn_wait(0.5);
}

/* ---- no X-Plane: the user has the file ------------------------------------------------------------ */

static void the_file(void)
{
    buf b;
    made_up(&b);
    write_to(at("apt.dat"), b.p, b.len, 1);
    write_to(at("words.dat"), "nothing of the kind\n", 20, 1);
    bn_open(1360, 860, 1.0f, at("sweatbox.conf"));
    to_page();
    CHECK(bn_sees(T(gui_xplane_choose_not_found)));
    shot("none");
    CHECK(bn_click_on(T(gui_xplane_choose_choose)));
    bn_wait(0.3);
    bn_type(at("words.dat"));
    bn_key(NK_KEY_ENTER);
    CHECK(until(T(gui_xplane_why_not_apt_dat)));
    shot("not-one");
    CHECK(bn_click_on(T(gui_xplane_file_file)) && (bn_frames(3), bn_click_on(T(gui_xplane_file_another))));
    bn_wait(0.3);
    bn_type(at("apt.dat"));
    bn_key(NK_KEY_ENTER);
    CHECK(until("Merrow Field"));
    CHECK(plat_exists(at("xplane-airports.index"), NULL));
    buf_free(&b);
    bn_close();
}

/* ---- found, looked at, taken ----------------------------------------------------------------------- */

static void taken(void)
{
    buf b;
    sbx_apt a;
    aptdat_options o;
    size_t stands = 0, i;
    made_up(&b);
    CHECK(plat_mkdir(at("X-Plane 12")) == 0 && plat_mkdir(at("X-Plane 12/Global Scenery")) == 0 &&
          plat_mkdir(at("X-Plane 12/Global Scenery/Global Airports")) == 0 && plat_mkdir(at(IN_12)) == 0);
    write_to(at(IN_12 "/apt.dat"), b.p, b.len, 1);
    CHECK(remove(at("sweatbox.conf")) == 0);
    aptdat_options_init(&o);
    bn_open(1360, 860, 1.0f, at("sweatbox.conf"));
    to_page();
    CHECK(until("Merrow Field") && !bn_sees(T(gui_xplane_choose_not_found)));
    find("small");
    CHECK(until_read() && bn_sees("Small Strip") && !bn_sees("Merrow Lake"));
    find("zzma");
    CHECK(until_read() && bn_sees("Merrow Field"));
    shot("page");
    CHECK(model()->now.d.ns == 0); /* nothing has changed yet */
    /* what to take */
    CHECK(bn_click_on(T(gui_xplane_take_gates)));
    CHECK(until_read());
    CHECK(bn_click_on(T(gui_xplane_take_holds)));
    CHECK(until_read());
    shot("less");
    o.gates = o.hold_points = 0;
    CHECK(by_itself(&b, "ZZMA", &o, &a) == 0);
    CHECK(bn_click_on(T(gui_xplane_take_use)));
    bn_wait(0.6);
    CHECK(same(&model()->now.d, &a));
    sbx_apt_free(&a);
    CHECK(bn_says(T(gui_xplane_used)));
    CHECK(ape_dirty(model()) && ape_undo_label(model()) == NULL);
    CHECK(sbx_apt_behind(state())->there);
    shot("taken");
    /* it is an airport like any other: changed, undone, and asked about */
    for (i = 0; i < model()->now.d.ns; i++)
        stands += model()->now.d.s[i].kind == SBX_PARKING;
    CHECK(stands > 0);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_key(NK_KEY_DEL);
    bn_wait(0.3);
    CHECK(model()->now.d.ns == 0);
    bn_key(NK_KEY_TEXT_UNDO);
    bn_wait(0.3);
    CHECK(model()->now.d.ns > 0);
    to_page();
    CHECK(until_read());
    o.gates = o.hold_points = 0; /* as it was chosen before */
    CHECK(bn_click_on(T(gui_xplane_take_use)));
    bn_wait(0.3);
    CHECK(bn_says(T(gui_edit_save_changes)));
    shot("asks");
    CHECK(bn_click_on(T(gui_edit_save_cancel)));
    bn_wait(0.3);
    CHECK(bn_sees(T(gui_xplane_take_use)) && model()->now.d.ns > 0);
    bn_chord(GK_ESC, 0);
    bn_wait(0.3);
    CHECK(!bn_sees(T(gui_xplane_take_use)) && bn_sees(T(gui_airport_tool_select)));
    buf_free(&b);
    bn_close();
}

/* ---- behind another airport -------------------------------------------------------------------------- */

static void traced(void)
{
    buf b;
    sbx_apt was;
    char z[60];
    uint64_t with, without;
    made_up(&b);
    bn_open(1000, 700, 1.0f, at("sweatbox.conf"));
    to_page();
    CHECK(until("Merrow Field"));
    find("ZZMA");
    CHECK(until_read());
    shot("small");
    CHECK(bn_click_on(T(gui_xplane_take_trace)));
    bn_wait(0.3);
    CHECK(bn_says(T(gui_xplane_take_trace_no_airport)));
    bn_chord(GK_ESC, 0);
    bn_wait(0.3);
    open_eizz(); /* half the world away */
    to_page();
    CHECK(until_read());
    CHECK(bn_click_on(T(gui_xplane_take_trace)));
    bn_wait(0.3);
    CHECK(bn_says(T(gui_xplane_take_trace_far)) && !sbx_apt_behind(state())->there);
    CHECK(bn_click_on(T(gui_xplane_back)));
    bn_wait(0.3);
    /* begun beside it */
    bn_chord('N', GK_MOD_CMD);
    bn_wait(0.3);
    CHECK(bn_click_on("53.42 -6.27"));
    snprintf(z, sizeof z, "%.3f %.3f", 5.0, 88.0);
    bn_type(z);
    CHECK(bn_click_on(T(gui_airport_begin_draw_begin)));
    bn_wait(0.3);
    {
        const sbc *c = sbx_apt_map(state());
        sbv_xy m;
        sbx_pt p;
        m.x = sbc_view(c)->cx;
        m.y = sbc_view(c)->cy;
        p = sbc_pt(c, m);
        CHECK(fabs(p.lat - 5.0) < 0.02 && fabs(p.lon - 88.0) < 0.02);
    }
    CHECK(sbx_apt_copy(&was, &model()->now.d) == 0);
    to_page();
    CHECK(until_read());
    CHECK(bn_click_on(T(gui_xplane_take_trace)));
    bn_wait(5.0);
    CHECK(sbx_apt_behind(state())->there && same(&was, &model()->now.d) && !ape_dirty(model()));
    shot("behind");
    with = bn_hash();
    CHECK(bn_click_on(T(gui_airport_map_show)) && (bn_frames(3), bn_click_on(T(gui_airport_map_show_xplane))));
    bn_wait(1.0);
    bn_move(500.0f, 300.0f);
    bn_wait(1.0);
    without = bn_hash();
    CHECK(with != without && sbx_apt_behind(state())->there);
    shot("hidden");
    sbx_apt_free(&was);
    buf_free(&b);
    bn_close();
}

/* ---- files that change, go or take long ---------------------------------------------------------------- */

static void in_between(void)
{
    static const char ONE[] = "I\n1200 made up\n\n1 10 0 0 ZZNW New One\n100 30 1 0 0.25 0 0 0 09 5.0 88.0 0 0 0 0 0 0 27 5.0 88.02 0 0 0 0 0 0\n\n99\n";
    buf b;
    int i;
    made_up(&b);
    bn_open(1360, 860, 2.0f, at("sweatbox.conf"));
    to_page();
    CHECK(until("Merrow Field"));
    shot("twice");
    write_to(at(IN_12 "/apt.dat"), ONE, sizeof ONE - 1u, 1);
    find("ZZSM");
    CHECK(until(T(gui_xplane_file_none_found)) && !bn_sees("Small Strip")); /* it was listed again */
    find("");
    CHECK(until("New One"));
    CHECK(remove(at(IN_12 "/apt.dat")) == 0);
    CHECK(bn_click_on(T(gui_xplane_take_points_few)));
    CHECK(until(T(gui_xplane_why_gone)));
    bn_close();
    /* a long one is given up, and the window goes on */
    write_to(at(IN_12 "/apt.dat"), b.p, b.len, (int)((60u << 20) / b.len));
    bn_open(1360, 860, 1.0f, at("sweatbox.conf"));
    to_page();
    CHECK(until(T(gui_xplane_file_listing)));
    CHECK(bn_click_on(T(gui_xplane_file_stop)));
    bn_wait(0.3);
    CHECK(!bn_says(T(gui_xplane_file_listing)) && bn_sees(T(gui_xplane_choose_which)));
    shot("stopped");
    CHECK(bn_click_on(T(gui_xplane_back)));
    bn_wait(0.3);
    CHECK(bn_sees(T(gui_airport_begin_title)));
    bn_close(); /* also while it is being listed */
    bn_open(1360, 860, 1.0f, at("sweatbox.conf"));
    to_page();
    CHECK(until(T(gui_xplane_file_listing)));
    for (i = 0; i < 50 && bn_says(TEXT(T(gui_xplane_file_listing), 0)); i++) {
        nap();
        bn_frames(1);
    }
    shot("listing");
    bn_close();
    CHECK(remove(at(IN_12 "/apt.dat")) == 0);
    buf_free(&b);
}

/* ---- the real one, by hand ------------------------------------------------------------------------------- */

static double now_s(void)
{
    struct timespec t;
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void real_one(const char *file, const char *ids)
{
    char one[16], z[700];
    double t0, t1, slow, t;
    FILE *f = fopen(at("sweatbox.conf"), "w");
    CHECK(f != NULL && fprintf(f, "xplane.apt=%s\n", file) > 0);
    if (f != NULL)
        fclose(f);
    bn_open(1360, 860, 1.0f, at("sweatbox.conf"));
    t0 = now_s();
    to_page();
    CHECK(until(T(gui_xplane_file_listing)));
    shot("real-listing");
    CHECK(until(TN(gui_xplane_file_count, 2)));
    printf("listed in %.2f s\n", now_s() - t0);
    shot("real-ready");
    while (sscanf(ids, "%15s", one) == 1) {
        size_t i, n = 0;
        ids += strspn(ids, " ") + strlen(one);
        t0 = now_s();
        find(one);
        if (!until_read()) {
            printf("%-5s not read\n", one);
            shot(one);
            continue;
        }
        t = now_s() - t0;
        snprintf(z, sizeof z, "%s-page", one);
        shot(z);
        CHECK(bn_click_on(T(gui_xplane_take_use)));
        bn_wait(0.5);
        if (bn_says(T(gui_edit_save_changes)))
            CHECK(bn_click_on(T(gui_edit_save_no)));
        bn_wait(1.0);
        shot(one);
        for (i = 0; i < model()->now.d.ns; i++)
            n += model()->now.d.s[i].npt;
        t0 = now_s();
        slow = 0.0;
        bn_move(500.0f, 500.0f);
        t1 = now_s();
        bn_press(0, 1);
        printf("      taking hold of the map %.1f ms\n", (now_s() - t1) * 1000.0);
        t0 = now_s();
        for (i = 0; i < 60; i++) { /* the map is dragged */
            double a = now_s();
            bn_move(500.0f + (float)i * 3.0f, 500.0f + (float)i);
            bn_frames(1);
            a = now_s() - a;
            slow = a > slow ? a : slow;
        }
        t1 = now_s();
        bn_press(0, 0);
        bn_frames(2);
        printf("%-5s read in %.2f s; %u parts, %u points, %d errors, %d other notes; a frame while the map is dragged %.1f ms, the slowest %.1f\n", one, t,
               (unsigned)model()->now.d.ns, (unsigned)n, model()->issues.errors, (int)model()->issues.n - model()->issues.errors, (t1 - t0) / 60.0 * 1000.0, slow * 1000.0);
        printf("      letting go of it %.1f ms\n", (now_s() - t1) * 1000.0);
        CHECK(model()->issues.errors == 0);
        for (i = 0; i < model()->now.d.ns && model()->now.d.s[i].kind != SBX_TAXIWAY; i++)
            ;
        if (i < model()->now.d.ns) { /* a point of the document is dragged */
            const sbc *c = sbx_apt_map(state());
            double px, py;
            unsigned long was = model()->now.rev;
            sbx_pt q = model()->now.d.s[i].pt[0];
            bn_key(NK_KEY_TEXT_SELECT_ALL);
            CHECK(bn_click_on(T(gui_airport_map_all)));
            bn_wait(0.6);
            sbv_screen(sbc_view(c), sbc_xy(c, q), &px, &py);
            bn_click((float)px, (float)py);
            bn_wait(0.6);
            bn_move((float)px, (float)py);
            bn_press(0, 1);
            t0 = now_s();
            slow = 0.0;
            for (i = 0; i < 60; i++) {
                double a = now_s();
                bn_move((float)px + (float)i, (float)py + (float)i);
                bn_frames(1);
                a = now_s() - a;
                slow = a > slow ? a : slow;
            }
            printf("      ... and while a point is dragged %.1f ms, the slowest %.1f", (now_s() - t0) / 60.0 * 1000.0, slow * 1000.0);
            bn_press(0, 0);
            bn_frames(2);
            printf("%s\n", model()->now.rev == was ? " (it did not move)" : "");
        }
        bn_key(NK_KEY_TEXT_UNDO);
        if (model()->now.d.ns > 0) { /* close up, with its signs */
            bn_move(560.0f, 480.0f);
            for (i = 0; i < 12; i++)
                bn_wheel(1.0f);
            bn_wait(1.0);
            snprintf(z, sizeof z, "%s-close", one);
            shot(z);
        }
        to_page();
        bn_wait(0.2);
    }
    bn_close();
}

void xplane_page(const char *to)
{
    const char *tmp = getenv("TMPDIR");
    shots = to;
    snprintf(dir, sizeof dir, "%s/sbxui-xp-%ld", tmp != NULL && tmp[0] ? tmp : "/tmp", (long)getpid());
    (void)plat_remove_tree(dir);
    CHECK(plat_mkdir(dir) == 0);
    CHECK(setenv("HOME", dir, 1) == 0);
    if (getenv("SBXUI_APTDAT") != NULL)
        real_one(getenv("SBXUI_APTDAT"), getenv("SBXUI_AIRPORTS") != NULL ? getenv("SBXUI_AIRPORTS") : "EIDW");
    else {
        the_file();
        taken();
        traced();
        in_between();
    }
    (void)plat_remove_tree(dir);
}
