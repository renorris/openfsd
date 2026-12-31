/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox window driven like a person does, without a display (bench.h,
 * desk.h): make sbx-check. With a directory it leaves pictures there. */
#define _POSIX_C_SOURCE 200809L /* mkdir, getcwd */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "bench.h"
#include "desk.h"
#include "sbxui.h"
#include "gui/sbxcanvas.h"
#include "gui/ui_sbxctl.h"
#include "sweatbox/native.h"
#include "text/gui.h"

static const char *shots;

/* The buttons and fields of the list, the panel, and the pages are in line. */
static int in_line(const ctl *t)
{
    const struct nk_rect all = bn_window();
    const float top = 41.0f, h = all.h - top;
    const sbv_view *v = sbc_view(t->c);
    if (t->desk == DESK_SESSIONS && t->s == NULL) { /* the first page: two halves, each with a button in its rows */
        const text_ref HEAD[] = {TR(gui_sweatbox_desk_sessions_running), TR(gui_sweatbox_desk_nav_scenarios), TR(gui_sweatbox_desk_nav_saved)};
        const float w = fminf(all.w - 48.0f, 760.0f), x = (float)(int)((all.w - w) / 2.0f), half = (w - 24.0f) / 2.0f;
        float from = all.h;
        bn_text z;
        int i;
        for (i = 0; i < 3; i++)
            from = bn_find(text_get(text_lang_now, HEAD[i]), 1, 0, &z) ? fminf(from, z.r.y) : from;
        return bn_ragged(nk_rect(x, from, half, all.h - from), 9.0f) == 0 && bn_ragged(nk_rect(x + w - half, from, half, all.h - from), 9.0f) == 0;
    }
    if (t->desk != DESK_SHUT) {
        const float nav = t->desk_nav, w = fminf(all.w - nav - 48.0f, 760.0f);
        return bn_ragged(nk_rect(0, top, nav, h), GW_EDGE) == 0 && bn_ragged(nk_rect(nav + (float)(int)((all.w - nav - w) / 2.0f), top, w, h), 0.0f) == 0;
    }
    return bn_ragged(nk_rect(0, top, v->x, h - 40.0f), GW_EDGE) == 0 && bn_ragged(nk_rect(v->x + v->w, top, all.w - v->x - v->w, h - 40.0f), GW_EDGE) == 0;
}

int control_in_line(void)
{
    const ctl *t = bn_w != NULL && sbw_tab_shown(bn_w) == SBW_CONTROL ? sbw_tab_state(bn_w, SBW_CONTROL) : NULL;
    /* in another language a word may be too long for its column: then the choices share the row by their words */
    return t == NULL || text_lang_now != 0 || sbw_modal(bn_w) || in_line(t);
}

/* The rows of an editor's panel, and of its cards to begin with, stand in equal columns between equal margins. */
int editor_in_line(const char *begin_title)
{
    const struct nk_rect all = bn_window();
    const float side = all.w < 1100.0f ? 300.0f : 330.0f;
    if (sbw_modal(bn_w))
        return 1;
    if (bn_find(begin_title, 1, 0, NULL))
        return bn_ragged(nk_rect((float)(int)((all.w - 560.0f) / 2.0f), 100.0f, 560.0f, all.h - 130.0f), 16.0f) == 0;
    return bn_ragged(nk_rect(all.w - side, 118.0f, side, all.h - 144.0f), GW_EDGE) == 0;
}

static void shot(const char *name)
{
    char z[600];
    const ctl *t = bn_w != NULL && sbw_tab_shown(bn_w) == SBW_CONTROL ? sbw_tab_state(bn_w, SBW_CONTROL) : NULL;
    int even = control_in_line();
    CHECK(t == NULL || t->unsaid == 0); /* every grey button says why */
    CHECK(even);
    if (!even)
        printf("  in %s\n", name);
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%.500s/%.80s.png", shots, name);
    (void)bn_shot(z);
}

/* Pictures of real airports: sbxui DIR FILE... */
static void airports(int n, char **file)
{
    int i, k;
    for (i = 0; i < n; i++) {
        static const struct {
            const char *name;
            double by;
        } view[] = {{"all", 1.0}, {"near", 4.0}, {"close", 14.0}, {"far", 0.25}};
        for (k = 0; k < 4; k++) {
            buf b;
            FILE *f = fopen(file[i], "rb");
            char z[600], t[4096];
            sbx_apt a;
            sbc *c;
            size_t got;
            const char *leaf = strrchr(file[i], '/') != NULL ? strrchr(file[i], '/') + 1 : file[i];
            buf_init(&b, SBX_FILE_MAX);
            while (f != NULL && (got = fread(t, 1, sizeof t, f)) > 0)
                buf_put(&b, t, got);
            if (f == NULL || sbx_airport_read(slice_make(b.p, b.len), &a, NULL, NULL) != 0) {
                fprintf(stderr, "cannot read %s\n", file[i]);
                bn_fails++;
                return;
            }
            fclose(f);
            buf_free(&b);
            bn_open(1280, 800, 1.0f, "");
            c = sbc_new();
            (void)sbc_airport(c, &a);
            bn_canvas(c);
            if (view[k].by > 1.0 || view[k].by < 1.0) {
                sbx_pt mid = {0, 0};
                (void)sbx_apt_centre(&a, &mid);
                sbc_look(c, mid, 1280.0 / sbc_view(c)->ppf / SBV_FT_PER_NM / view[k].by);
                bn_canvas(c);
            }
            snprintf(z, sizeof z, "%s-%s", leaf, view[k].name);
            shot(z);
            printf("%s: %u vertices", z, (unsigned)bn_vertices());
            { /* moved a little every frame, as with the mouse */
                sbx_pt mid = {0, 0};
                double nm = 1280.0 / sbc_view(c)->ppf / SBV_FT_PER_NM;
                clock_t from = clock();
                int f60;
                (void)sbx_apt_centre(&a, &mid);
                for (f60 = 0; f60 < 60; f60++) {
                    mid.lon += nm / 60.0 / 200.0;
                    sbc_look(c, mid, nm);
                    bn_canvas(c);
                    (void)bn_vertices(); /* the triangles are made for it */
                }
                printf(", %.2f ms a frame while it moves\n", 1000.0 * (double)(clock() - from) / CLOCKS_PER_SEC / 60.0);
            }
            bn_close();
            sbc_free(c);
            sbx_apt_free(&a);
        }
    }
}

/* ---- the map -------------------------------------------------------------------------- */

static int overlap(struct nk_rect a, struct nk_rect b)
{
    return a.x < b.x + b.w && a.x + a.w > b.x && a.y < b.y + b.h && a.y + a.h > b.y;
}

/* A canvas of its own over the whole of a window, to look at closely. */
static void test_canvas(void)
{
    static const char *const RUNWAYS[] = {"10L", "28R", "10R", "28L", "19", "01"};
    sbx_pt mid = desk_at(0, 0);
    bn_text t;
    int i, rich, step;
    for (rich = 0; rich < 2; rich++) {
        sbc *c = sbc_new();
        double all;
        bn_open(1280, 800, 1.0f, "");
        /* asked for before the canvas has a size, it is right in the first frame */
        CHECK(sbc_airport(c, desk_apt(rich)) == 0);
        bn_canvas(c);
        all = sbc_view(c)->ppf;
        CHECK(all * 10400 > 1280 * 0.5 && all * 8000 > 800 * 0.8);
        sbc_fit_airport(c);
        bn_canvas(c);
        CHECK(sbc_view(c)->ppf == all);
        sbc_free(c);
        c = sbc_new();
        CHECK(sbc_airport(c, desk_apt(rich)) == 0);
        sbc_look(c, mid, 2.0);
        bn_canvas(c);
        CHECK(fabs(sbc_view(c)->ppf * 2.0 * SBV_FT_PER_NM - 800.0) < 1.0);
        /* from close up to far out: names of taxiways are not on runways, no name is on a
         * stand, and runways have all their numbers or none */
        for (step = 0; step < 46; step++) {
            int seen = 0;
            sbc_look(c, mid, 0.25 * pow(1.12, step));
            bn_canvas(c);
            for (i = 0; bn_find("", 0, i, &t); i++) {
                int k, runway = 0;
                size_t s;
                for (k = 0; k < 6; k++)
                    runway |= strcmp(t.text, RUNWAYS[k]) == 0;
                seen += runway;
                for (s = 0; s < desk_apt(rich)->ns; s++) {
                    const sbx_surface *q = &desk_apt(rich)->s[s];
                    double x0, y0, x1, y1;
                    size_t j;
                    if (q->kind == SBX_PARKING && sbc_view(c)->ppf > 0.05) {
                        sbv_screen(sbc_view(c), sbc_xy(c, q->pt[0]), &x0, &y0);
                        CHECK(!overlap(t.r, nk_rect((float)x0 - 2.0f, (float)y0 - 2.0f, 4.0f, 4.0f)));
                    }
                    if (q->kind != SBX_RUNWAY || runway || bn_like(t.text, bn_fill(T(gui_sweatbox_map_scale_feet), "*")) ||
                        bn_like(t.text, bn_fill(T(gui_sweatbox_map_scale_miles), "*")))
                        continue;
                    for (j = 0; j + 1u < q->npt; j++) {
                        sbv_rect r;
                        r.x = t.r.x;
                        r.y = t.r.y;
                        r.w = t.r.w;
                        r.h = t.r.h;
                        sbv_screen(sbc_view(c), sbc_xy(c, q->pt[j]), &x0, &y0);
                        sbv_screen(sbc_view(c), sbc_xy(c, q->pt[j + 1u]), &x1, &y1);
                        CHECK(!sbv_band_meets(x0, y0, x1, y1, 50.0 * sbc_view(c)->ppf, r));
                    }
                }
            }
            if (sbc_view(c)->ppf * 12000 < 700.0) /* all of it is in view */
                CHECK(seen == 6 || (seen == 0 && bn_count("EIZZ") == 1));
        }
        bn_close();
        sbc_free(c);
    }
}

/* A long line whose last points are one place, or nearly: it is as wide at its end as everywhere. */
static double apart;
static void long_line(sbc *c)
{
    sbv_xy p[3];
    int i;
    for (i = 0; i < 3; i++) {
        p[i] = sbv_world(sbc_view(c), 100, 300);
        p[i].x += i == 0 ? 0.0 : 800.0 / sbc_view(c)->ppf;
        p[i].y += i == 2 ? apart / sbc_view(c)->ppf : 0.0;
    }
    sbc_line(c, SBC_UNDER, p, 3, 3.0f, 0.0f, nk_rgb(255, 255, 255));
}

static void test_ends(void)
{
    static const float scale[] = {1.0f, 1.5f, 2.0f};
    size_t i;
    for (i = 0; i < 2u * (sizeof scale / sizeof scale[0]); i++) {
        sbc *c = sbc_new();
        double middle, end;
        apart = i & 1u ? 0.3 : 0.0;
        bn_open(1000, 600, scale[i / 2u], "");
        sbc_look(c, desk_at(0, 0), 2.0);
        bn_canvas(c);
        bn_canvas_with(c, long_line);
        middle = bn_ink(300, 280, 320);
        end = bn_ink(895, 280, 320);
        CHECK(middle > 2.0 && middle < 5.0);
        CHECK(fabs(end - middle) < 0.4);
        if (fabs(end - middle) >= 0.4)
            printf("a line %.2f wide is %.2f at its end\n", middle, end);
        bn_close();
        sbc_free(c);
    }
}

/* ---- the window's own files ------------------------------------------------------------ */

static void test_dir(void)
{
    /* nothing is written before a setting changes, so these need not be there */
    bn_open(1000, 700, 1.0f, "");
    CHECK(strcmp(sbw_dir(bn_w), "") == 0);
    bn_close();
    bn_open(1000, 700, 1.0f, "/nowhere/of client/sweatbox.conf");
    CHECK(strcmp(sbw_dir(bn_w), "/nowhere/of client") == 0);
    bn_close();
    bn_open(1000, 700, 1.0f, "sweatbox.conf");
    CHECK(strcmp(sbw_dir(bn_w), ".") == 0);
    bn_close();
}

/* ---- the Control tab ---- */

static void control(int w, int h, float scale, int n)
{
    bn_open(w, h, scale, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(n);
    bn_frames(8);
}

static const char *cmd_line(void) { return ((ctl *)sbw_tab_state(bn_w, SBW_CONTROL))->line; }
static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

/* The number behind a heading of the list, -1: there is no such heading. */
static int headed(const char *heading)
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

/* "Cleared for take-off 28R", as it is on the button for this aircraft. */
static const char *take_off(const char *cs) { return bn_fill(T(gui_sweatbox_action_take_off), desk_find(cs) != NULL ? desk_find(cs)->runway : "?"); }

/* An instruction out of the menu of the aircraft selected, by typing. */
static void from_menu(const char *words)
{
    bn_wait(0.5);
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_aircraft_more))));
    bn_type(words);
    bn_key(NK_KEY_ENTER);
}

static void heard(void *ctx, const char *line) { gw_copy(ctx, 400, line); }

/* How far the aircraft selected is from the middle of what can be seen of the map, between the list and the panel. */
static double off_middle(void)
{
    const sbv_view *v = sbc_view(tab()->c);
    const ctl_pose *p = ctl_pose_of(tab(), tab()->sel);
    double x, y;
    CHECK(p != NULL && v->x >= 300.0f && v->x + v->w <= 1060.5f);
    if (p == NULL)
        return 1e9;
    sbv_screen(v, sbc_xy(tab()->c, p->at), &x, &y);
    return hypot(x - (double)(v->x + v->w / 2.0f), y - (double)(v->y + v->h / 2.0f));
}

/* The row of an aircraft in the list, not on its name: that can be on the map, too. */
static void click_row(const char *cs)
{
    bn_text x;
    int i, row = 0;
    for (i = 0; !row && bn_find(cs, 1, i, &x); i++)
        row = x.r.x < 100.0f;
    CHECK(row);
    if (row)
        bn_click(x.r.x + 150.0f, x.r.y + 6.0f);
}

/* A click on an aircraft's row: it is selected, and goes to the middle of the map. */
static void test_row(void)
{
    const sbv_view *v;
    double ppf;
    bn_text x;
    int n, i;
    control(1360, 860, 1.0f, 16);
    v = sbc_view(tab()->c);
    ppf = v->ppf;
    /* on the map, though not under the panel; far outside of it; and a parked one */
    click_row("RYR4CX");
    bn_wait(0.05);
    CHECK(tab()->sel == desk_find("RYR4CX")->session && off_middle() > 30.0); /* one sees where it goes */
    bn_wait(0.5);
    CHECK(off_middle() < 3.0);
    click_row("EIABC");
    bn_wait(0.5);
    CHECK(tab()->sel == desk_find("EIABC")->session && off_middle() < 12.0); /* it flies on */
    click_row("EIDEF");
    bn_wait(0.5);
    CHECK(off_middle() < 12.0 && v->ppf == ppf); /* how much is seen stays */
    /* once: then the map is the user's again, until the next click there, on the same row too */
    bn_drag(700.0f, 600.0f, 520.0f, 500.0f);
    bn_wait(1.0);
    CHECK(off_middle() > 150.0);
    click_row("EIDEF");
    bn_wait(0.5);
    CHECK(off_middle() < 2.0 && v->ppf == ppf);
    /* the button of a row is a command, and leaves the map alone */
    bn_drag(700.0f, 600.0f, 520.0f, 500.0f);
    n = desk_sent();
    ppf = v->cx;
    for (i = 0; bn_find(take_off("EIN45P"), 1, i, &x) && x.r.x > 300.0f; i++) {}
    bn_click(x.r.x + 4.0f, x.r.y + 4.0f);
    bn_wait(0.5);
    CHECK(desk_sent() == n + 1 && strstr(desk_last(), ": cto") != NULL && v->cx == ppf && tab()->sel == desk_find("EIDEF")->session);
    /* while a line asks for another aircraft its row only names it */
    click_row("EIN9KR");
    bn_wait(0.5);
    CHECK(off_middle() < 2.0);
    ctl_write(tab(), "giveway ");
    bn_wait(0.2);
    ppf = v->cx;
    click_row("RYR4CX");
    bn_wait(0.5);
    CHECK(v->cx == ppf && tab()->sel == desk_find("EIN9KR")->session && strcmp(cmd_line(), "giveway ryr4cx") == 0);
    /* a way that is being drawn is kept for its aircraft */
    ctl_write(tab(), "taxi a");
    bn_wait(0.2);
    click_row("RYR4CX");
    bn_wait(0.5);
    CHECK(tab()->sel == desk_find("RYR4CX")->session && cmd_line()[0] == '\0' && off_middle() < 2.0);
    click_row("EIN9KR");
    bn_wait(0.5);
    CHECK(strcmp(cmd_line(), "taxi a") == 0 && off_middle() < 2.0);
    ctl_write(tab(), "");
    /* on the map a click selects, and nothing moves */
    ppf = v->cx;
    ctl_select(tab(), desk_find("RYR4CX")->session, 1);
    bn_wait(0.5);
    CHECK(v->cx == ppf);
    /* from very close: on the ground it stays so; one in the air has a mile around it, as with a click on the pointer at the map's edge */
    bn_move(680.0f, 400.0f);
    bn_wheel(12.0f);
    bn_wait(0.3);
    ppf = v->ppf;
    CHECK((double)v->w / ppf < 0.9 * 6076.12);
    click_row("EIN9KR");
    bn_wait(0.5);
    CHECK(v->ppf == ppf && off_middle() < 2.0);
    ctl_select(tab(), desk_find("EIABC")->session, 1); /* it is not in view: a pointer at the edge goes there */
    bn_wait(0.5);
    CHECK(v->ppf == ppf && bn_sees_like(bn_fill(T(gui_sweatbox_map_away), "EIABC", "*")));
    ctl_select(tab(), desk_find("EIN9KR")->session, 1);
    click_row("EIABC");
    bn_wait(0.5);
    CHECK(v->ppf < ppf && fabs((double)v->h / v->ppf - 6076.12) < 700.0 && off_middle() < 2.0);
    bn_close();
}

/* One that comes down without a landing clearance waits for the instructor, until it has one. */
static void test_final(void)
{
    const char *land = bn_fill(T(gui_sweatbox_action_clear_to_land), "28L");
    char cs[12], last[400] = "";
    bn_text x;
    int i, n;
    control(1360, 860, 1.0f, 0);
    desk_fly(1.0);
    CHECK(sbx_sim_command(desk_sim(), 0, "add i l j 28l 6 a320", heard, last) == 0);
    sbx_sim_set_paused(desk_sim(), 0);
    bn_wait(1.5);
    CHECK(desk_nac == 1);
    if (desk_nac != 1) {
        bn_close();
        return;
    }
    snprintf(cs, sizeof cs, "%s", desk_ac[0].callsign);
    CHECK(headed(T(gui_sweatbox_list_waiting)) == 1 && headed(T(gui_sweatbox_list_moving)) == -1);
    CHECK(bn_find(land, 1, 0, &x) && x.r.x < 300.0f);
    CHECK(bn_find(desk_ac[0].status, 1, 0, &x) && nk_color_u32(x.col) == nk_color_u32(GW_WARN));
    click_row(cs);
    bn_wait(0.5);
    shot("final-waits");
    for (i = n = 0; bn_find(desk_find(cs)->status, 1, i, &x); i++) /* on its row and at the head of the panel */
        n += nk_color_u32(x.col) == nk_color_u32(GW_WARN);
    CHECK(n == 2 && bn_count(land) == 2);
    n = desk_sent();
    for (i = 0; bn_find(land, 1, i, &x) && x.r.x > 300.0f; i++) {}
    bn_click(x.r.x + 4.0f, x.r.y + 4.0f);
    CHECK(desk_sent() == n + 1 && strstr(desk_last(), ": cl 28l") != NULL);
    bn_wait(1.1); /* its record comes once a second */
    CHECK(desk_find(cs)->cleared_land && bn_count(land) == 0); /* also with the mouse still there, when no row goes elsewhere */
    for (i = n = 0; bn_find(desk_find(cs)->status, 1, i, &x); i++)
        n += nk_color_u32(x.col) == nk_color_u32(GW_WARN);
    CHECK(i == 2 && n == 0);
    bn_move(680.0f, 700.0f);
    bn_wait(0.2);
    CHECK(headed(T(gui_sweatbox_list_waiting)) == -1 && headed(T(gui_sweatbox_list_moving)) == 1);
    shot("final-cleared");
    bn_close();
}

static void test_control(void)
{
    int n;
    control(1360, 860, 1.0f, 16);
    shot("control");
    CHECK(headed(T(gui_sweatbox_list_waiting)) == 5);
    /* an aircraft is selected and told something by a click */
    CHECK(bn_click_on("EIN12A"));
    bn_wait(0.5);
    shot("holding");
    n = desk_sent();
    CHECK(bn_click_on(take_off("EIN12A")));
    CHECK(desk_sent() == n + 1);
    CHECK(strcmp(desk_last(), "EIN12A: cto") == 0);
    bn_click_on("EIABC");
    bn_wait(0.5);
    shot("downwind");
    bn_click_on("EIXYZ");
    bn_wait(0.5);
    shot("flying");
    CHECK(bn_cut_text() == 0);
    bn_close();
}

/* Where a place of the made-up airport is on the screen. */
static void on_map(double e, double n, float *x, float *y)
{
    const ctl *t = sbw_tab_state(bn_w, SBW_CONTROL);
    double px, py;
    sbv_screen(sbc_view(t->c), sbc_xy(t->c, desk_at(e, n)), &px, &py);
    *x = (float)px;
    *y = (float)py;
}

static void click_map(double e, double n, int button)
{
    float x, y;
    on_map(e, n, &x, &y);
    if (button == 0)
        bn_click(x, y);
    else {
        bn_move(x, y);
        bn_press(1, 1);
        bn_press(1, 0);
        bn_frames(0);
    }
}


/* Wait until an aircraft of the real simulation is in this state, at most so many seconds of the window. */
static v2_sbx_aircraft *until(const char *cs, int st, double most)
{
    double end = bn_now + most;
    v2_sbx_aircraft *a = desk_find(cs);
    while (bn_now < end && ((a = desk_find(cs)) == NULL || a->st != st))
        bn_frames(6);
    CHECK(a != NULL && a->st == st);
    if (a == NULL || a->st != st)
        printf("%s: wanted status %d, it is %s (%d)\n", cs, st, a ? a->status : "gone", a ? a->st : -1);
    return a;
}

/* The bars across ways where they hold short, on the part of the map that is in view: yellow, over a dark edge. */
typedef struct {
    float x[8], y[8];
    int n;
} bars;

static void bar(void *ud, float x0, float y0, float x1, float y1, float width, struct nk_color col)
{
    bars *b = ud;
    if (width < 2.5f || width > 3.5f || nk_color_u32(col) != nk_color_u32(GW_WARN) || hypotf(x1 - x0, y1 - y0) < 17.0f || b->n == 8)
        return;
    b->x[b->n] = (x0 + x1) / 2.0f;
    b->y[b->n++] = (y0 + y1) / 2.0f;
}

/* How many there are with all of the airport in view; -1 when one of them is not there from close by. */
static int bars_near_and_far(void)
{
    sbc *c = tab()->c;
    bars all, near_;
    int i, k, lost = 0;
    memset(&all, 0, sizeof all);
    sbc_fit_airport(c);
    bn_wait(0.3);
    sbc_each_line(c, bar, &all);
    for (i = 0; i < all.n; i++) {
        memset(&near_, 0, sizeof near_);
        bn_move(all.x[i], all.y[i]);
        bn_wheel(6.0f);
        bn_wait(0.3);
        sbc_each_line(c, bar, &near_);
        for (k = 0; k < near_.n && hypotf(near_.x[k] - all.x[i], near_.y[k] - all.y[i]) > 3.0f; k++) {}
        lost += k == near_.n;
        sbc_fit_airport(c);
        bn_wait(0.3);
    }
    return lost ? -1 : all.n;
}

/* The real simulation behind the real window: an aircraft is put on a stand,
 * taxied by clicking, takes off, goes round and lands. */
static void test_flight(void)
{
    const v2_sbx_aircraft *a;
    char cs[11];
    int i;
    control(1360, 860, 1.0f, 0);
    desk_fly(20.0);
    bn_wait(0.5);
    /* a new one: on a stand, by a click on the map */
    CHECK(bn_click_on(T(gui_sweatbox_control_add)));
    CHECK(bn_sees(T(gui_sweatbox_map_banner_stand)));
    click_map(-2000, -540, 0);
    CHECK(strncmp(desk_last(), "add i l j @", 11) == 0);
    bn_wait(0.5);
    CHECK(desk_nac == 1);
    shot("add-stand");
    if (desk_nac != 1) {
        printf("add: %s\n", desk_last());
        bn_close();
        return;
    }
    snprintf(cs, sizeof cs, "%s", desk_ac[0].callsign);
    bn_chord(GK_ESC, 0);
    CHECK(!bn_sees(T(gui_sweatbox_map_banner_stand)));
    /* it is selected on the list; Taxi begins the instruction, clicks go on with it */
    CHECK(bn_click_on(cs));
    bn_wait(0.5);
    sbc_fit_airport(tab()->c); /* the panel is over a part of it now */
    bn_wait(0.2);
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_taxi))));
    CHECK(strcmp(cmd_line(), "taxi ") == 0);
    CHECK(bn_sees(T(gui_sweatbox_map_banner_taxi)));
    click_map(2000, 1700, 0);   /* along A */
    CHECK(strncmp(cmd_line(), "taxi ", 5) == 0 && strlen(cmd_line()) > 5u);
    click_map(4500, 2600, 0);   /* the runway, at its 28R end */
    printf("by clicking: %s\n", cmd_line());
    CHECK(strstr(cmd_line(), "28r") != NULL);
    CHECK(tab()->planned == 1);
    CHECK(bn_sees(bn_fill(T(gui_sweatbox_map_hold_short), "28R")));
    shot("taxi");
    /* it holds short of the runway that it crosses, too: nobody has to say so, and the map shows both */
    CHECK(tab()->plan.nhold == 2 && strstr(cmd_line(), " hs ") == NULL);
    CHECK(bn_sees(bn_fill(T(gui_sweatbox_map_hold_short), "19")));
    CHECK(bars_near_and_far() == 2);
    bn_key(NK_KEY_ENTER);
    CHECK(strstr(desk_last(), ": taxi ") != NULL);
    CHECK(cmd_line()[0] == '\0');
    bn_wait(0.5);
    CHECK(bn_sees(bn_fill(T(gui_sweatbox_map_hold_short), "19")) && bn_sees(bn_fill(T(gui_sweatbox_map_hold_short), "28R")));
    CHECK(bars_near_and_far() == 2); /* and on its way once it has the instruction */
    shot("taxi-sent");
    a = until(cs, SBX_ST_HOLD_SHORT, 60.0);
    CHECK(a != NULL && strcmp(a->hold_short, "19") == 0);
    bn_wait(0.5);
    CHECK(bars_near_and_far() == 2); /* it stands at the first */
    CHECK(bn_click_on(bn_fill(T(gui_sweatbox_action_cross_runway), "19")));
    CHECK(strstr(desk_last(), ": cross 19") != NULL);
    bn_wait(0.5);
    CHECK(bars_near_and_far() == 1); /* it is let over that one */
    a = until(cs, SBX_ST_HOLD_SHORT, 60.0);
    if (a == NULL)
        return;
    bn_wait(0.5);
    CHECK(bn_sees(T(gui_sweatbox_action_line_up)));
    from_menu(T(gui_sweatbox_action_take_off_left)); /* it has an IFR plan: that is seldom said */
    CHECK(strstr(desk_last(), ": ctomlt") != NULL);
    until(cs, SBX_ST_DOWNWIND, 60.0);
    bn_wait(0.5);
    shot("pattern");
    for (i = 0; i < 100 && !bn_sees(T(gui_sweatbox_action_turn_base)); i++)
        bn_wait(0.1); /* once it is past the threshold */
    bn_wait(0.4);
    CHECK(bn_click_on(T(gui_sweatbox_action_turn_base)));
    until(cs, SBX_ST_FINAL, 60.0);
    bn_wait(0.5);
    from_menu(T(gui_sweatbox_action_full_stop));
    CHECK(strstr(desk_last(), ": fs") != NULL);
    bn_wait(0.5);
    /* where it leaves the runway: the button, and a click on a taxiway that meets it; A does not */
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_exit_at))));
    CHECK(strcmp(cmd_line(), "exit ") == 0 && bn_sees(T(gui_sweatbox_map_banner_exit)));
    CHECK(bn_count(T(gui_sweatbox_offer_taxiway)) == 0); /* clicked on the map: no list hangs over it */
    click_map(1500, 1700, 0);
    CHECK(strcmp(cmd_line(), "exit ") == 0);
    click_map(-1000, 2200, 0);
    CHECK(strcmp(cmd_line(), "exit f") == 0);
    shot("exit");
    bn_key(NK_KEY_ENTER);
    CHECK(strstr(desk_last(), ": exit f") != NULL);
    a = until(cs, SBX_ST_CLEAR, 60.0);
    CHECK(a != NULL && strcmp(a->on, "F") == 0);
    bn_wait(0.5);
    /* how fast it taxies is in the menu; what is missing is typed */
    from_menu(T(gui_sweatbox_action_taxi_speed));
    CHECK(strcmp(cmd_line(), "tspd ") == 0);
    bn_type("12");
    bn_key(NK_KEY_ENTER);
    CHECK(strstr(desk_last(), ": tspd 12") != NULL);
    bn_wait(0.5);
    CHECK(desk_find(cs) != NULL && desk_find(cs)->want_kt == 12);
    shot("landed");
    /* and to a stand, with a right click on it from the map */
    click_map(-2000, 600, 1);
    printf("to a stand: %s\n", cmd_line());
    CHECK(strstr(cmd_line(), "taxi ") != NULL && strchr(cmd_line(), '@') != NULL);
    CHECK(tab()->planned == 1);
    if (tab()->planned != 1)
        printf("no way: %s\n", tab()->plan_err);
    CHECK(bn_cut_text() == 0);
    bn_close();
}

/* Pushed back by a click, shown on its way, told another one by points beside the taxiways. */
static void test_ways(void)
{
    const v2_sbx_aircraft *a;
    const v2_sbx_route *r;
    char cs[11];
    uint64_t id;
    double was;
    control(1360, 860, 1.0f, 0);
    desk_fly(4.0);
    bn_wait(0.5);
    CHECK(sbx_sim_command(desk_sim(), 0, "add i l j @104 A320", NULL, NULL) == 0);
    bn_wait(1.0);
    CHECK(desk_nac == 1);
    snprintf(cs, sizeof cs, "%s", desk_ac[0].callsign);
    id = desk_ac[0].session;
    CHECK(bn_click_on(cs));
    bn_wait(0.5);
    CHECK(sbxc_route(sbw_box(bn_w), id) == NULL); /* it stands */
    /* the taxiway, on the side where its nose is to be */
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_push))));
    CHECK(strcmp(cmd_line(), "push ") == 0 && bn_sees(T(gui_sweatbox_map_banner_push)));
    CHECK(tab()->planned == 1 && tab()->plan.back + 1u == tab()->plan.npt); /* where it goes without more */
    { /* 150 ft from where it will stand, on that side */
        const double side = fabs(sbx_angle(tab()->plan.nose, 0.0)) < 90.0 ? tab()->plan.nose : tab()->plan.nose + 180.0;
        const sbv_xy p = sbc_xy(tab()->c, sbx_offset(tab()->plan.pt[tab()->plan.npt - 1u], sbx_norm360(side), 150.0 / 6076.12));
        double x, y;
        sbv_screen(sbc_view(tab()->c), p, &x, &y);
        bn_click((float)x, (float)y);
    }
    printf("pushed: %s\n", cmd_line());
    CHECK(strcmp(cmd_line(), "push k 003") == 0); /* the way K goes there */
    CHECK(tab()->planned == 1);
    ctl_look(tab());
    sbc_look(tab()->c, tab()->pose[0].at, 0.5);
    bn_frames(3);
    shot("push");
    bn_key(NK_KEY_ENTER);
    bn_wait(4.0);
    r = sbxc_route(sbw_box(bn_w), id);
    CHECK(r != NULL && r->back > 0 && r->back + 1u == r->npoint);
    shot("push-going");
    a = until(cs, SBX_ST_HOLD, 60.0);
    CHECK(a != NULL && a->on[0] != '\0');
    bn_wait(0.5);
    CHECK(sbxc_route(sbw_box(bn_w), id) == NULL);
    /* told a way: it is on the map while the aircraft is selected */
    bn_type("taxi 28r");
    bn_key(NK_KEY_ENTER);
    sbc_fit_airport(tab()->c);
    bn_wait(5.0);
    r = sbxc_route(sbw_box(bn_w), id);
    CHECK(r != NULL && r->nhold > 0);
    CHECK(bn_sees(bn_fill(T(gui_sweatbox_map_hold_short), "28R")));
    shot("way");
    bn_chord(GK_ESC, 0);
    bn_wait(0.5);
    ctl_select(tab(), 0, 0);
    bn_wait(0.2);
    CHECK(!bn_sees(bn_fill(T(gui_sweatbox_map_hold_short), "28R")));
    ctl_select(tab(), id, 1);
    bn_wait(0.2);
    /* off the taxiways, by points: a click beside them is one, with Shift anywhere */
    CHECK(bn_click_on(T(gui_sweatbox_action_hold)));
    until(cs, SBX_ST_HOLD, 60.0);
    bn_wait(0.5);
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_taxi_other))));
    click_map(300, 500, 0);
    CHECK(sbr_is_point(cmd_line() + 5, strlen(cmd_line()) - 5u, &(sbx_pt){0, 0}));
    bn_hold(NK_KEY_SHIFT, 1);
    click_map(200, 1700, 0);
    CHECK(tab()->planned == 1 && tab()->route.n == 2);
    click_map(900, 1300, 0);
    CHECK(tab()->route.n == 3);
    click_map(1000, 1500, 0);
    CHECK(tab()->route.n == 4);
    click_map(1000, 1500, 1); /* the right button takes the last one back */
    CHECK(tab()->route.n == 3);
    bn_hold(NK_KEY_SHIFT, 0);
    click_map(4500, 2600, 0);
    printf("by points: %s\n", cmd_line());
    CHECK(tab()->planned == 1 && strstr(cmd_line(), "28r") != NULL);
    shot("points");
    was = tab()->plan.length_ft;
    CHECK(was > 1000.0);
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    r = sbxc_route(sbw_box(bn_w), id);
    CHECK(r != NULL && fabs((double)r->length_ft - was) < 60.0); /* it goes as it was shown */
    until(cs, SBX_ST_HOLD_SHORT, 200.0);
    CHECK(bn_cut_text() == 0);
    bn_close();
}

/* Is it on the map, not beside it? */
static int on_the_map(const bn_text *q)
{
    const sbv_view *v = sbc_view(((ctl *)sbw_tab_state(bn_w, SBW_CONTROL))->c);
    return q->r.x > v->x && q->r.x < v->x + v->w && q->r.y > v->y && q->r.y < v->y + v->h;
}

/* The runways' numbers are always there and never move for aircraft, whose tags go around them. */
static void test_numbers(void)
{
    static const char *const RUNWAYS[] = {"10L", "28R", "10R", "28L", "19", "1"};
    static struct nk_rect at[2][40][6];
    static unsigned char seen[2][40][6];
    int pass, step, i, k, ends = 0;
    ctl *t;
    control(1360, 860, 1.0f, 40);
    desk_session[0].paused = 1;
    desk_tell();
    bn_wait(0.5);
    t = tab();
    CHECK(t->npose == 40);
    shot("numbers");
    for (pass = 0; pass < 2; pass++) {
        if (pass == 0) { /* alone */
            while (desk_nac > 0)
                desk_forget(desk_ac[0].session);
        } else {
            desk_scene(40);
            desk_session[0].paused = 1;
        }
        bn_wait(0.5);
        if (pass == 1)
            ctl_select(t, desk_find("EIN12A")->session, 0);
        t->side = SIDE_ADD; /* what hangs over the map is the same, too */
        bn_wait(0.5);
        for (step = 0; step < 40; step++) {
            double ppf;
            const sbv_view *v = sbc_view(t->c);
            bn_text q;
            sbc_look(t->c, desk_at(0, 0), 0.6 * pow(1.1, step));
            bn_frames(2);
            ppf = sbc_view(t->c)->ppf;
            if (ppf * 10400.0 < 200.0)
                break;
            for (i = 0; bn_find("", 0, i, &q); i++)
                for (k = 0; k < 6; k++)
                    if (strcmp(q.text, RUNWAYS[k]) == 0 && on_the_map(&q)) {
                        at[pass][step][k] = q.r;
                        seen[pass][step][k] = 1;
                    }
            for (k = 0; k < 6; k++) {
                const sbx_apt *a = desk_apt(1);
                const sbx_surface *s = &a->s[k / 2];
                double x, y;
                sbv_screen(sbc_view(t->c), sbc_xy(t->c, s->pt[k % 2 ? s->npt - 1u : 0]), &x, &y);
                if (x < (double)(v->x + 25.0f) || x > (double)(v->x + v->w - 25.0f) || y < (double)(v->y + 46.0f) || y > (double)(v->y + v->h - 40.0f)) /* the end is not in view, or at its edge */
                    continue;
                ends++;
                CHECK(seen[pass][step][k]);
            }
            if (pass == 0)
                continue;
            CHECK(memcmp(seen[0][step], seen[1][step], 6) == 0);
            for (k = 0; k < 6; k++) {
                if (!seen[1][step][k])
                    continue;
                CHECK(at[0][step][k].x == at[1][step][k].x && at[0][step][k].y == at[1][step][k].y);
                for (i = 0; bn_find("", 0, i, &q); i++) /* nothing is written over it */
                    if (strcmp(q.text, RUNWAYS[k]) != 0 && on_the_map(&q))
                        CHECK(!overlap(q.r, at[1][step][k]));
            }
            if (step == 12)
                shot("numbers-far");
            if (step == 22)
                shot("numbers-farther");
        }
        CHECK(step > 20);
    }
    CHECK(ends > 150);
    bn_close();
}

/* What the window shows twice in a row when nothing happens is the same. */
static int still(void)
{
    uint64_t h;
    bn_frames(2);
    h = bn_hash();
    bn_frames(1);
    if (bn_hash() != h)
        return 0;
    bn_frames(7);
    return bn_hash() == h;
}

/* A refusal: over the command field, with the line to be corrected there; sent again it goes away. */
static void test_errors(void)
{
    bn_text a, b;
    control(1360, 860, 1.0f, 16);
    desk_session[0].paused = 1; /* nothing moves */
    desk_tell();
    bn_click_on("EIN12A");
    bn_wait(0.5);
    CHECK(bn_find(take_off("EIN12A"), 1, 0, &a));
    desk_refuse("cto", "No, the runway is not clear.");
    bn_type("cto 270");
    CHECK(bn_find(take_off("EIN12A"), 1, 0, &b) && a.r.y == b.r.y);
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "EIN12A: cto 270") == 0);
    bn_wait(0.3);
    /* over the command field, on its left edge, and nowhere on the map or in the list */
    {
        int i, over = 0, else_ = 0;
        bn_text z;
        for (i = 0; bn_find("No, the runway is not clear.", 1, i, &z); i++) {
            over += z.r.y > 860.0f - 80.0f && z.r.y + z.r.h < 860.0f - 40.0f;
            else_ += z.r.y <= 860.0f - 80.0f && z.r.x < 1060.0f;
        }
        CHECK(over == 1 && else_ == 0);
    }
    shot("error");
    CHECK(bn_find(take_off("EIN12A"), 1, 0, &b) && a.r.x == b.r.x && a.r.y == b.r.y); /* nothing moved for it */
    CHECK(still());
    /* the line is back to be corrected, all of it marked: the next letter would begin a new one */
    CHECK(strcmp(cmd_line(), "cto 270") == 0);
    CHECK(sbw_focused(bn_w) == EDIT_CMD);
    bn_key(NK_KEY_RIGHT); /* behind it */
    bn_key(NK_KEY_BACKSPACE);
    CHECK(strcmp(cmd_line(), "cto 27") == 0);
    bn_type("5");
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "EIN12A: cto 275") == 0);
    bn_wait(0.3);
    CHECK(tab()->nerr == 0 && !tab()->toast_on); /* put right: it goes away */
    /* a line that is refused here already */
    bn_type("NOBODY, cto");
    bn_key(NK_KEY_ENTER);
    CHECK(tab()->toast_on);
    CHECK(bn_sees(bn_fill(T(gui_sweatbox_line_not_here), "NOBODY")));
    bn_chord(GK_ESC, 0);
    CHECK(!tab()->toast_on);
    bn_close();
}

/* The command line by the keyboard alone. */
static void test_keys(void)
{
    int n;
    control(1360, 860, 1.0f, 16);
    /* typing goes to it without a click */
    bn_type("ct");
    CHECK(strcmp(cmd_line(), "ct") == 0 && sbw_focused(bn_w) == EDIT_CMD);
    CHECK(tab()->hint.n >= 4);
    shot("offers");
    bn_key(NK_KEY_DOWN);
    CHECK(tab()->offer == 1);
    CHECK(strcmp(cmd_line(), "ct") == 0);
    bn_key(NK_KEY_UP);
    bn_key(NK_KEY_TAB);
    CHECK(strncmp(cmd_line(), "cto", 3) == 0);
    bn_chord(GK_ESC, 0);
    if (cmd_line()[0]) /* the offers first, then the line */
        bn_chord(GK_ESC, 0);
    CHECK(cmd_line()[0] == '\0');
    /* another aircraft than the one selected, several commands */
    bn_type("ein12a, sq 4321; id");
    n = desk_sent();
    bn_key(NK_KEY_ENTER);
    CHECK(desk_sent() == n + 2);
    CHECK(strcmp(desk_line(-2), "EIN12A: sq 4321") == 0 && strcmp(desk_line(-1), "EIN12A: id") == 0);
    /* history */
    bn_type("p");
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "p") == 0);
    bn_wait(0.3);
    CHECK(bn_sees(T(gui_sweatbox_control_go_on)));
    bn_type("half");
    bn_key(NK_KEY_UP);
    CHECK(strcmp(cmd_line(), "p") == 0);
    bn_key(NK_KEY_UP);
    CHECK(strcmp(cmd_line(), "ein12a, sq 4321; id") == 0);
    bn_key(NK_KEY_DOWN);
    bn_key(NK_KEY_DOWN);
    CHECK(strcmp(cmd_line(), "half") == 0); /* what was being written comes back */
    /* one of the offers taken with the mouse, in the middle of a line: the cursor stays behind it */
    bn_chord(GK_ESC, 0);
    bn_type("ein45p, ct");
    CHECK(bn_click_on("ctomlt"));
    bn_type("x");
    CHECK(strncmp(cmd_line(), "ein45p, ctomltx", 15) == 0);
    bn_chord(GK_ESC, 0);
    if (cmd_line()[0])
        bn_chord(GK_ESC, 0);
    bn_type("half");
    /* shortcuts are not typed, and what is typed is no shortcut */
    n = desk_sent();
    bn_chord('P', GK_MOD_CMD);
    CHECK(desk_sent() == n + 1 && strcmp(desk_last(), "un") == 0);
    CHECK(strcmp(cmd_line(), "half") == 0);
    bn_chord(GK_ESC, 0);
    bn_chord(GK_ESC, 0);
    bn_chord(GK_F1 + 1, 0);
    CHECK(tab()->sel != 0 && sct_waits(ctl_sel(tab())) == 2);
    bn_chord('T', GK_MOD_CMD);
    CHECK(strcmp(cmd_line(), "taxi ") == 0);
    CHECK(bn_count(T(gui_sweatbox_offer_taxiway)) == 0); /* the way is clicked on the map: no list hangs over it */
    bn_key(NK_KEY_TAB);
    CHECK(strcmp(cmd_line(), "taxi ") == 0 && bn_count(T(gui_sweatbox_offer_taxiway)) > 3); /* unless it is asked for */
    bn_chord(GK_ESC, 0);
    CHECK(strcmp(cmd_line(), "taxi ") == 0 && bn_count(T(gui_sweatbox_offer_taxiway)) == 0);
    bn_type("a");
    CHECK(strcmp(cmd_line(), "taxi a") == 0);
    CHECK(bn_count(T(gui_sweatbox_offer_taxiway)) > 1);  /* or something is typed */
    bn_close();
}

/* A click on a runway's number is a click on that end of it, wherever the number found room. */
static void test_signs(void)
{
    static const char *const no[] = {"10L", "28R", "10R", "28L", "19", "01"};
    static const int size[][2] = {{1360, 860}, {1000, 620}, {900, 560}};
    size_t k, i;
    for (k = 0; k < sizeof size / sizeof size[0]; k++) {
        int seen = 0;
        control(size[k][0], size[k][1], 1.0f, 16);
        ctl_select(tab(), desk_find("RYR4CX")->session, 1);
        bn_wait(0.5);
        sbc_fit_airport(tab()->c); /* beside the panel */
        bn_wait(0.2);
        for (i = 0; i < sizeof no / sizeof no[0]; i++) {
            const sbv_view *v = sbc_view(tab()->c);
            char want[8];
            size_t n, w;
            bn_text x;
            int nth;
            bn_chord('T', GK_MOD_CMD); /* first: what to click then hangs over the map */
            bn_wait(0.2);
            for (nth = 0; bn_find(no[i], 1, nth, &x); nth++)
                if (x.r.x > (float)v->x && x.r.x + x.r.w < (float)(v->x + v->w) && x.r.y > (float)v->y && x.r.y + x.r.h < (float)(v->y + v->h))
                    break;
            if (!bn_find(no[i], 1, nth, &x))
                continue; /* no room for it in this window */
            seen++;
            bn_click(x.r.x + x.r.w / 2.0f, x.r.y + x.r.h / 2.0f);
            for (w = 0; no[i][w] != '\0'; w++)
                want[w] = (char)(no[i][w] >= 'A' ? no[i][w] - 'A' + 'a' : no[i][w]);
            want[w] = '\0';
            n = strlen(cmd_line());
            CHECK(n > w && strcmp(cmd_line() + n - w, want) == 0);
            if (n <= w || strcmp(cmd_line() + n - w, want) != 0)
                printf("number %s in %d x %d at %.0f,%.0f (map %.0f,%.0f %.0f x %.0f): %s\n", no[i], size[k][0], size[k][1],
                       (double)x.r.x, (double)x.r.y, (double)v->x, (double)v->y, (double)v->w, (double)v->h, cmd_line());
            bn_chord(GK_ESC, 0);
            bn_chord(GK_ESC, 0);
            ctl_select(tab(), desk_find("RYR4CX")->session, 1);
            bn_wait(0.5);
        }
        CHECK(seen >= (k < 2u ? 5 : 4)); /* in the smallest, the buttons are over one end */
        bn_close();
    }
}

/* Rows come, go and are sorted while the mouse is over the list. */
static void test_list(void)
{
    ctl *t;
    v2_sbx_aircraft *a;
    bn_text x, y;
    char cs[11];
    control(1000, 620, 1.0f, 16);
    t = tab();
    ctl_drop_open(t, MENU_SORT, nk_rect(200, 46, 26, 27));
    bn_frames(1);
    bn_click_on(T(gui_sweatbox_menu_by_callsign));
    bn_move(600.0f, 300.0f);
    bn_frames(3);
    CHECK(strcmp(t->list.row[0].ac.callsign, "AFR61JK") == 0);
    CHECK(bn_find("EIN12A", 1, 0, &x));
    bn_move(x.r.x + 20.0f, x.r.y + 6.0f);
    bn_frames(2);
    /* two before it go, one comes, one is given another name: under the mouse nothing moves */
    a = desk_find("AFR61JK");
    snprintf(a->callsign, sizeof a->callsign, "ZZZ1");
    desk_ac[desk_nac] = *desk_find("BAW837");
    snprintf(desk_ac[desk_nac].callsign, sizeof desk_ac[0].callsign, "AAA1");
    desk_ac[desk_nac++].session = 999;
    desk_tell();
    bn_wait(0.3);
    CHECK(bn_find("EIN12A", 1, 0, &y) && x.r.y == y.r.y && x.r.x == y.r.x);
    bn_click(x.r.x + 20.0f, x.r.y + 6.0f);
    CHECK(strcmp(t->sel_cs, "EIN12A") == 0);
    /* what is too long for its row stands whole beside it, once the mouse has been there for a moment */
    a = desk_find("EIN12A");
    snprintf(a->status, sizeof a->status, "%s", "Heading 250, cleared ILS 28R, to land behind it, and so on");
    desk_tell();
    ctl_select(t, 0, 0); /* the panel would say it, too */
    bn_move(600.0f, 300.0f);
    bn_frames(3);
    CHECK((bn_find("EIN12A", 1, 0, &x) && x.r.x < 230.0f) || (bn_find("EIN12A", 1, 1, &x) && x.r.x < 230.0f)); /* the other one is on the map */
    bn_move(x.r.x + 20.0f, x.r.y + 6.0f);
    bn_frames(2);
    CHECK(!bn_sees(a->status));
    bn_wait(1.0);
    CHECK(bn_sees(a->status));
    bn_click(x.r.x + 20.0f, x.r.y + 6.0f);
    /* away from the list it is put in order */
    bn_move(600.0f, 300.0f);
    bn_frames(3);
    CHECK(strcmp(t->list.row[0].ac.callsign, "AAA1") == 0);
    CHECK(strcmp(t->list.row[t->list.n - 1u].ac.callsign, "ZZZ1") == 0);
    CHECK(strcmp(t->sel_cs, "EIN12A") == 0);
    /* scrolled: what is seen stays when rows above it go */
    bn_move(100.0f, 400.0f);
    bn_wheel(-3.0f);
    bn_frames(2);
    CHECK(t->list_y > 0);
    snprintf(cs, sizeof cs, "%s", t->list.row[(int)((float)t->list_y / 38.0f) + 1].ac.callsign);
    bn_move(600.0f, 300.0f);
    bn_frames(2);
    CHECK(bn_find(cs, 1, 0, &x));
    desk_forget(999); /* the first row */
    bn_wait(0.3);
    CHECK(t->list.n == 16);
    CHECK(bn_find(cs, 1, 0, &y) && x.r.y == y.r.y);
    /* the search */
    bn_chord('F', GK_MOD_CMD);
    CHECK(sbw_focused(bn_w) == EDIT_FILTER);
    bn_type("waiting");
    CHECK(t->list.n == 5);
    CHECK(bn_sees(bn_fill(T(gui_sweatbox_list_matching), 5, 16)));
    shot("filter");
    bn_close();
}

/* The aircraft selected goes while something is begun for it, and the
 * connection is lost in the middle of a taxi instruction. */
static void test_gone(void)
{
    int n;
    bn_text x;
    uint64_t id;
    control(1360, 860, 1.0f, 16);
    bn_click_on("EIN12A");
    bn_wait(0.5);
    bn_type("sq 43");
    CHECK(bn_find(bn_ask(T(gui_sweatbox_aircraft_more)), 1, 0, &x));
    n = desk_sent();
    desk_forget(desk_find("EIN12A")->session);
    bn_wait(1.5);
    CHECK(tab()->sel == 0);
    CHECK(!bn_sees(bn_ask(T(gui_sweatbox_aircraft_more))));
    CHECK(cmd_line()[0] == '\0');                 /* it is not there for somebody else */
    bn_click(x.r.x + 2.0f, x.r.y + 5.0f);         /* where that button was, there is the map */
    CHECK(desk_sent() == n);
    bn_key(NK_KEY_UP);
    CHECK(strcmp(cmd_line(), "sq 43") == 0);      /* and what was written is not lost */
    bn_type("21");
    bn_key(NK_KEY_ENTER);
    CHECK(desk_sent() == n);                      /* not sent for nobody */
    CHECK(bn_sees(bn_fill(T(gui_sweatbox_line_for_aircraft), 2, "sq")));
    bn_chord(GK_ESC, 0);
    /* a connection lost while clicking a way */
    bn_click_on("SAS1Q");
    bn_wait(0.5);
    id = tab()->sel;
    bn_type("taxi k");
    click_map(-1000, 1650, 0);
    CHECK(strncmp(cmd_line(), "taxi ", 5) == 0);
    bn_net(SBW_LOST, "The server does not answer.");
    bn_wait(3.0);
    shot("lost");
    CHECK(bn_sees(T(gui_sweatbox_nothing_lost)));
    CHECK(tab()->sel == id && strncmp(cmd_line(), "taxi ", 5) == 0);
    n = desk_sent();
    bn_key(NK_KEY_ENTER);
    bn_click(700, 300);
    bn_chord(GK_ESC, 0);
    bn_type("xx");
    CHECK(desk_sent() == n && strncmp(cmd_line(), "taxi ", 5) == 0 && strstr(cmd_line(), "xx") == NULL);
    desk_slow = 12; /* the aircraft come a little after the rest */
    bn_net(SBW_ONLINE, NULL);
    bn_wait(0.1);
    CHECK(tab()->sel == id);
    bn_wait(1.5);
    CHECK(tab()->sel == id && ctl_sel(tab()) != NULL);
    CHECK(strncmp(cmd_line(), "taxi ", 5) == 0);
    CHECK(!bn_sees(T(gui_sweatbox_nothing_lost)));
    if (sbw_focused(bn_w) != EDIT_CMD)
        bn_key(NK_KEY_TAB);
    bn_key(NK_KEY_ENTER);
    CHECK(desk_sent() == n + 1 && strncmp(desk_last(), "SAS1Q: taxi ", 12) == 0);
    /* two clicks where one of the waiting is chosen do not press what comes up below */
    bn_chord(GK_ESC, 0);
    bn_chord(GK_ESC, 0);
    CHECK(tab()->sel == 0);
    bn_wait(0.5);
    n = desk_sent();
    {
        int i;
        for (i = 0; bn_find("EIN45P", 1, i, &x) && x.r.x > 300.0f; i++) {
        }
        CHECK(bn_find("EIN45P", 1, i, &x)); /* on the list */
    }
    bn_click(x.r.x + 4.0f, x.r.y + 4.0f);
    bn_click(x.r.x + 4.0f, x.r.y + 4.0f);
    CHECK(strcmp(tab()->sel_cs, "EIN45P") == 0);
    CHECK(desk_sent() == n);
    bn_close();
}

/* A command that comes from somewhere else than the page that is open. */
static void say(const char *line)
{
    ctl_say(tab(), 0, line);
    bn_wait(0.3);
}

/* Every way in which there is nothing to steer, and what to do about it. */
static void test_states(void)
{
    int n;
    control(1000, 640, 1.0f, 0);
    bn_net(SBW_NO_NET, NULL);
    bn_frames(3);
    shot("state-none");
    CHECK(bn_sees(T(gui_sweatbox_nothing_no_network)) && bn_cut_text() == 0);
    bn_click_on(T(gui_sweatbox_nothing_edit)); /* what can be done without one */
    CHECK(sbw_tab_shown(bn_w) == SBW_SCENARIO);
    bn_close();
    bn_open(1000, 640, 1.0f, "");
    bn_net(SBW_CONNECTING, NULL);
    bn_frames(3);
    shot("state-connecting");
    CHECK(bn_sees(T(gui_sweatbox_nothing_connecting)) && !still()); /* something goes round */
    bn_net(SBW_FAILED, "Wrong password for account 1000001.");
    bn_frames(3);
    shot("state-failed");
    CHECK(bn_sees("Wrong password"));
    bn_click_on(T(gui_sweatbox_nothing_retry));
    CHECK(desk_retries == 1);
    bn_net(SBW_LOST, "");
    bn_frames(3);
    CHECK(bn_sees(T(gui_sweatbox_nothing_lost)));
    bn_click_on(T(gui_sweatbox_nothing_retry)); /* now, not only when the program tries again by itself */
    CHECK(desk_retries == 2);
    desk_supported = 0;
    bn_net(SBW_ONLINE, NULL);
    bn_frames(5);
    shot("state-unsupported");
    CHECK(bn_sees(T(gui_sweatbox_nothing_unsupported)));
    bn_close();
    bn_open(1000, 640, 1.0f, "");
    desk_reset();
    desk_server.enabled = 0;
    desk_server.may_admin = 0;
    bn_net(SBW_ONLINE, NULL);
    bn_frames(5);
    shot("state-off");
    CHECK(bn_sees(T(gui_sweatbox_nothing_off)) && !bn_sees(T(gui_sweatbox_nothing_switch_on)));
    desk_server.may_admin = 1;
    desk_tell();
    bn_wait(0.5); /* a button that came by itself is seen first */
    n = desk_sent();
    bn_click_on(T(gui_sweatbox_nothing_switch_on));
    CHECK(desk_sent() == n + 1 && strcmp(desk_last(), "sweatbox on") == 0);
    bn_wait(0.5);
    /* on: there is no session yet; one is opened, and wants an airport first */
    CHECK(bn_sees(T(gui_sweatbox_place_start_title)));
    shot("state-first");
    CHECK(bn_cut_text() == 0);
    bn_key(NK_KEY_BACKSPACE); /* what stands there is marked: no airport, so it is asked for once the session is there */
    bn_click_on(T(gui_sweatbox_desk_start));
    CHECK(strcmp(desk_last(), "open") == 0);
    bn_wait(0.5);
    CHECK(tab()->s != NULL && tab()->desk == DESK_SHUT && tab()->menu == MENU_PLACES);
    shot("state-places");
    /* or without: an airport opens one by itself, and there is the map */
    say("close");
    CHECK(tab()->s == NULL);
    say("airport EIZZ");
    bn_wait(0.2);
    CHECK(tab()->s != NULL && tab()->desk == DESK_SHUT && tab()->apt != NULL);
    bn_close();
    bn_open(1000, 640, 1.0f, "");
    desk_server.may_operate = desk_server.may_admin = 0;
    bn_net(SBW_ONLINE, NULL);
    bn_frames(5);
    shot("state-forbidden");
    CHECK(bn_sees(T(gui_sweatbox_nothing_forbidden)) && bn_sees(bn_fill(T(gui_sweatbox_nothing_forbidden_text), "I1 (8)")));
    CHECK(bn_cut_text() == 0);
    bn_close();
}

/* No command was refused by the simulation since line number n of the conversation. */
static void none_refused(int n)
{
    const sbxc_line *l[256];
    size_t k, i;
    k = sbxc_lines(sbw_box(bn_w), (uint32_t)n, l, 256);
    for (i = 0; i < k; i++) {
        CHECK(l[i]->kind != V2_SBX_R_ERROR);
        if (l[i]->kind == V2_SBX_R_ERROR)
            printf("refused: %s\n", l[i]->text);
    }
}

static void write_in(const char *label, float dy, const char *z)
{
    bn_text x;
    CHECK(bn_find(label, 1, 0, &x));
    if (!bn_find(label, 1, 0, &x))
        return;
    bn_click(x.r.x + 12.0f, x.r.y + dy);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type(z);
}

/* The same into the field at the right of a label. */
static void write_right(const char *label, const char *z)
{
    bn_text x;
    CHECK(bn_find(label, 1, 0, &x));
    bn_click(x.r.x + 176.0f, x.r.y + 8.0f);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type(z);
}

/* And into one of the Settings page, in a wide window: its fields end at the right side of the page. */
static void write_setting(const char *label, const char *z)
{
    bn_text x;
    CHECK(bn_find(label, 1, 0, &x));
    bn_click(x.r.x + 760.0f - 150.0f, x.r.y + 10.0f);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type(z);
}

/* Where the blue button of the form for new aircraft is. */
static bn_text add_button(void)
{
    bn_text x;
    int n = bn_count(T(gui_sweatbox_add_add));
    memset(&x, 0, sizeof x);
    CHECK(bn_find(T(gui_sweatbox_add_add), 1, n - 1, &x) && n >= 2); /* the other one is in the bar */
    return x;
}

static void press_add(void)
{
    bn_text x = add_button();
    bn_click(x.r.x + 4.0f, x.r.y + 4.0f);
}

/* Its list beside this label hangs down, and this is chosen there. */
static void hang(const char *label)
{
    bn_text x;
    CHECK(bn_find(label, 1, bn_count(label) - 1, &x));
    bn_click(x.r.x + 140.0f, x.r.y + 8.0f); /* beyond the longest label */
    CHECK(tab()->adding.list != 0);
}

static void choose(const char *label, const char *what)
{
    hang(label);
    bn_click_on(what);
    CHECK(tab()->adding.list == 0);
}

static const char *nm(const char *miles) { return bn_fill(T(gui_sweatbox_add_miles), miles); }

/* New aircraft, one by one and many at once; the real simulation takes every line. */
static void test_add(void)
{
    int n, i, sent;
    float x, y;
    uint64_t first;
    bn_text a, b;
    control(1360, 860, 1.0f, 0);
    desk_fly(1.0);
    bn_wait(0.5);
    bn_click_on(T(gui_sweatbox_control_add));
    /* the first of a session: on a stand that suits it, with nothing to choose */
    CHECK(tab()->add_how == ADD_STAND);
    a = add_button();
    shot("add-stand");
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0 && bn_dots() == 0);
    press_add();
    CHECK(strncmp(desk_last(), "add i l j @", 11) == 0);
    bn_wait(0.3);
    /* it is selected, and the form is closed */
    CHECK(desk_nac == 1 && tab()->sel == desk_ac[0].session && tab()->side == SIDE_AIRCRAFT);
    n = desk_sent();
    bn_click_on(T(gui_sweatbox_control_add));
    press_add(); /* and the one after it: not on the same stand again */
    bn_wait(0.3);
    CHECK(desk_sent() == n + 1 && strcmp(desk_line(-1), desk_line(-2)) != 0);
    CHECK(desk_nac == 2);
    /* on final: with the form, then on the map; the button has not gone far */
    bn_click_on(T(gui_sweatbox_control_add));
    CHECK(tab()->add_how == ADD_STAND); /* as the last time */
    bn_click_on(T(gui_sweatbox_add_on_final));
    b = add_button();
    CHECK(b.r.x == a.r.x && b.r.y >= a.r.y && b.r.y < a.r.y + 40.0f);
    choose(T(gui_sweatbox_add_distance), nm("6"));
    press_add();
    CHECK(strcmp(desk_last(), "add i l j 28r 6") == 0); /* the active runway */
    bn_wait(0.3);
    CHECK(desk_nac == 3);
    sbc_look(tab()->c, desk_at(0, 0), 9.0); /* further out, for a place on the final */
    bn_click_on(T(gui_sweatbox_control_add));
    bn_frames(2);
    n = desk_sent();
    {
        double px, py;
        const sbx_surface *r = &desk_apt(1)->s[0];
        sbv_xy from = sbc_xy(tab()->c, r->pt[0]), to = sbc_xy(tab()->c, r->pt[r->npt - 1u]), p; /* the other end: nobody is there */
        double len = hypot(from.x - to.x, from.y - to.y), miles = 3.0;
        p.x = from.x + (from.x - to.x) / len * miles * SBV_FT_PER_NM;
        p.y = from.y + (from.y - to.y) / len * miles * SBV_FT_PER_NM;
        sbv_screen(sbc_view(tab()->c), p, &px, &py);
        x = (float)px;
        y = (float)py;
    }
    CHECK(x > 330.0f && x < 1050.0f && y > 90.0f && y < 590.0f);
    bn_move(x, y + 5.0f);
    bn_frames(2);
    CHECK(bn_sees_like(bn_fill(T(gui_sweatbox_map_add_final), "*", "10L")));
    shot("add-final-map");
    /* a click beside a list that hangs down closes it, and adds nothing */
    hang(T(gui_sweatbox_add_kind));
    bn_click(x, y + 5.0f);
    CHECK(desk_sent() == n && tab()->adding.list == 0 && tab()->side == SIDE_ADD);
    bn_click(x, y + 5.0f);
    CHECK(desk_sent() == n + 1 && strcmp(desk_last(), "add i l j 10l 3") == 0);
    bn_wait(0.3);
    /* the form stays for the next one, and the new one is selected */
    CHECK(desk_nac == 4 && tab()->side == SIDE_ADD && desk_find(tab()->sel_cs) != NULL && strcmp(desk_find(tab()->sel_cs)->runway, "10L") == 0);
    /* inbound from a direction */
    bn_click_on(T(gui_sweatbox_add_inbound));
    hang(T(gui_sweatbox_add_from));
    bn_type("200");
    bn_key(NK_KEY_ENTER);
    CHECK(tab()->adding.list == 0 && tab()->add.bearing == 200);
    choose(T(gui_sweatbox_add_distance), nm("10"));
    bn_click_on(T(gui_sweatbox_add_more));
    write_right(T(gui_sweatbox_add_altitude), "3000");
    shot("add-inbound");
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    press_add();
    CHECK(strcmp(desk_last(), "add i l j -200 10 3000") == 0);
    bn_wait(0.3);
    CHECK(desk_nac == 5);
    bn_click_on(T(gui_sweatbox_control_add));
    bn_click(700.0f, 180.0f);
    CHECK(strstr(desk_last(), " -") != NULL && strstr(desk_last(), " 3000") != NULL); /* the altitude was chosen by hand: it stays */
    bn_wait(0.3);
    CHECK(desk_nac == 6);
    /* what kind, in words or by its type; the letters narrow the list */
    choose(T(gui_sweatbox_add_kind), T(gui_sweatbox_add_light));
    CHECK(tab()->add.kind == SBA_LIGHT);
    hang(T(gui_sweatbox_add_kind));
    shot("add-kinds");
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0 && bn_dots() == 0);
    bn_type("a33");
    bn_frames(2);
    CHECK(bn_sees("A333") && bn_sees("A332") && !bn_sees(T(gui_sweatbox_add_business)));
    shot("add-types");
    bn_type("3");
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(tab()->add.type, "A333") == 0 && tab()->add.kind == SBA_HEAVY);
    hang(T(gui_sweatbox_add_kind));
    bn_type("q0");
    bn_frames(2);
    CHECK(bn_sees(T(gui_sweatbox_add_nothing)));
    bn_key(NK_KEY_ENTER); /* nothing is chosen by that */
    CHECK(strcmp(tab()->add.type, "A333") == 0);
    bn_chord(GK_ESC, 0); /* and Esc closes the list, not the form */
    bn_frames(2);
    CHECK(tab()->adding.list == 0 && tab()->side == SIDE_ADD);
    choose(T(gui_sweatbox_add_kind), T(gui_sweatbox_add_airliner));
    /* many at once: three arrivals, 5 NM apart, on the runway that the others land on */
    bn_click_on(T(gui_sweatbox_add_on_final));
    CHECK(tab()->add.runway[0] != '\0');
    choose(T(gui_sweatbox_add_count), "3");
    CHECK(bn_sees(T(gui_sweatbox_add_apart)) && bn_sees(nm("5")));
    shot("add-three");
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0 && bn_dots() == 0);
    n = desk_nac;
    sent = desk_sent();
    CHECK(bn_click_on(bn_fill(TN(gui_sweatbox_add_add_many, 3), 3)));
    { /* this airport names no airlines, so they come one by one; each 5 NM behind the one before */
        double miles[3] = {0, 0, 0};
        char want[32];
        CHECK(desk_sent() == sent + 3);
        snprintf(want, sizeof want, "add i l j %s ", tab()->add.runway);
        for (i = 0; want[i] != '\0'; i++)
            want[i] = want[i] >= 'A' && want[i] <= 'Z' ? (char)(want[i] - 'A' + 'a') : want[i];
        for (i = 0; i < 3; i++) {
            CHECK(strncmp(desk_line(i - 3), want, strlen(want)) == 0);
            CHECK(slice_to_double(slice_cstr(desk_line(i - 3) + strlen(want)), &miles[i]) == 0);
        }
        CHECK(miles[0] >= 8.0 && miles[1] == miles[0] + 5.0 && miles[2] == miles[1] + 5.0);
    }
    bn_wait(0.3);
    CHECK(desk_nac == n + 3 && tab()->side == SIDE_AIRCRAFT);
    for (first = 0, i = 0; i < desk_nac; i++)
        first = desk_ac[i].session == tab()->sel ? tab()->sel : first;
    CHECK(first != 0 && ctl_sel(tab())->st == SBX_ST_FINAL);
    /* heavy ones, for which there is no word in `arrivals`: one command each, one behind the other */
    bn_click_on(T(gui_sweatbox_control_add));
    CHECK(tab()->add.count == 1); /* one again, so that nobody adds many without a choice */
    choose(T(gui_sweatbox_add_kind), T(gui_sweatbox_add_heavy));
    choose(T(gui_sweatbox_add_count), "2");
    choose(T(gui_sweatbox_add_apart), nm("8"));
    n = desk_sent();
    CHECK(bn_click_on(bn_fill(TN(gui_sweatbox_add_add_many, 2), 2)));
    CHECK(desk_sent() == n + 2 && strncmp(desk_line(-2), "add i h j ", 10) == 0 && strncmp(desk_line(-1), "add i h j ", 10) == 0);
    bn_wait(0.3);
    /* departures: the server finds the stands */
    bn_click_on(T(gui_sweatbox_control_add));
    bn_click_on(T(gui_sweatbox_add_on_stand));
    choose(T(gui_sweatbox_add_kind), T(gui_sweatbox_add_mixed));
    hang(T(gui_sweatbox_add_count));
    bn_type("60");
    bn_frames(2);
    CHECK(bn_sees(bn_fill(T(gui_sweatbox_add_no_number), 1, SBA_MOST))); /* so many are not possible */
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("7");
    bn_key(NK_KEY_ENTER);
    CHECK(tab()->add.count == 7);
    CHECK(bn_click_on(bn_fill(TN(gui_sweatbox_add_add_many, 7), 7)));
    CHECK(strcmp(desk_last(), "departures 7") == 0);
    bn_wait(0.3);
    none_refused(0);
    CHECK(desk_nac > 12);
    /* what the server refuses leaves the form as it is */
    bn_click_on(T(gui_sweatbox_control_add));
    desk_refuse("add", "No stand of this airport is large enough.");
    choose(T(gui_sweatbox_add_kind), T(gui_sweatbox_add_airliner));
    first = tab()->sel;
    press_add();
    bn_wait(0.3);
    CHECK(tab()->side == SIDE_ADD && tab()->sel == first);
    bn_close();
}

/* What was added is not selected when that would send a command to the wrong aircraft. */
static void test_add_selects(void)
{
    uint64_t was;
    control(1360, 860, 1.0f, 0);
    desk_fly(1.0);
    bn_wait(0.5);
    bn_click_on(T(gui_sweatbox_control_add));
    press_add();
    bn_wait(0.3);
    was = tab()->sel;
    CHECK(was != 0);
    bn_type("hold");
    bn_click_on(T(gui_sweatbox_control_add));
    press_add();
    bn_wait(3.0);
    CHECK(desk_nac == 2 && tab()->sel == was && tab()->side == SIDE_AIRCRAFT && strcmp(cmd_line(), "hold") == 0);
    bn_close();
}

/* ---- files, sessions, settings ---- */

#define TMP "build/sbxui.tmp"
static const char SCENARIO[] = "{\"format\": \"openfsd scenario\", \"version\": 1, \"title\": \"Two in the pattern\", \"airport\": \"EIZZ\",\n"
                               " \"briefing\": \"Both ask for taxi at once.\\nThe second one reads back the wrong runway: it is to be caught.\",\n"
                               " \"aircraft\": [{\"callsign\": \"EIN9\", \"type\": \"A320\", \"at\": {\"final\": \"10R\", \"distance\": 8}, "
                               "\"plan\": {\"rules\": \"IFR\"}, \"after\": 300}]}\n";

static int put_file(const char *path, const char *z, size_t n)
{
    FILE *f = fopen(path, "wb");
    int ok = f != NULL && fwrite(z, 1, n, f) == n;
    if (f != NULL && fclose(f) != 0)
        ok = 0;
    CHECK(ok);
    return ok;
}

static void here(const char *leaf, char *out, size_t cap)
{
    char d[700] = "";
    CHECK(getcwd(d, sizeof d) != NULL);
    snprintf(out, cap, "%s/%s/%s", d, TMP, leaf);
}

/* ---- several windows, links, files that are not to be written ---- */

static int has(const char *path, const char *want)
{
    static char z[20000];
    FILE *f = fopen(path, "rb");
    size_t n = f != NULL ? fread(z, 1, sizeof z - 1u, f) : 0;
    z[n] = '\0';
    if (f != NULL)
        (void)fclose(f);
    return f != NULL && strstr(z, want) != NULL;
}

/* Two windows with the same settings file, the first one open all the time. */
static void test_two_windows(void)
{
    char conf[800], a[800], c[800], old[800], z[3 * 800 + 60];
    sbw *w1, *w2;
    buf b;
    (void)mkdir(TMP, 0755);
    here("two.conf", conf, sizeof conf);
    here("a.scenario.json", a, sizeof a);
    here("c.scenario.json", c, sizeof c);
    here("old.scenario.json", old, sizeof old);
    (void)put_file(a, SCENARIO, sizeof SCENARIO - 1u);
    (void)put_file(c, SCENARIO, sizeof SCENARIO - 1u);
    snprintf(z, sizeof z, "both=0\nkept=yes\nrecent.0=%s\n", old);
    (void)put_file(conf, z, strlen(z));
    bn_open(1000, 700, 1.0f, conf);
    w1 = bn_w;
    w2 = bn_second(conf);
    if (w2 != NULL) {
        buf_init(&b, SBX_FILE_MAX);
        CHECK(sbw_load(w1, a, &b) == 0);
        buf_free(&b);
        sbw_conf_set(w1, "first", "1");
        sbw_conf_set(w1, "both", "1");
        buf_init(&b, SBX_FILE_MAX);
        CHECK(sbw_load(w2, c, &b) == 0);
        buf_free(&b);
        sbw_conf_set(w2, "second", "2");
        sbw_conf_set(w2, "both", "2");
        sbw_free(w2);
    }
    CHECK(has(conf, "second=2") && has(conf, "both=2") && !has(conf, "first="));
    bn_close(); /* the first: its file is on top, and nothing of the second is gone */
    CHECK(has(conf, "first=1") && has(conf, "second=2") && has(conf, "both=1") && has(conf, "kept=yes"));
    snprintf(z, sizeof z, "recent.0=%s\nrecent.1=%s\nrecent.2=%s\n", a, c, old);
    CHECK(has(conf, z));
    bn_open(1000, 700, 1.0f, conf); /* what is not changed is not written: another window's stays */
    (void)put_file(conf, "both=3\n", 7);
    sbw_conf_set(bn_w, "first", "4");
    bn_close();
    CHECK(has(conf, "both=3\n") && has(conf, "first=4") && !has(conf, "second"));
    /* a file that is none is forgotten, in the file that all windows share too; until it is used again */
    snprintf(z, sizeof z, "recent.0=%s\nrecent.1=%s\n", old, c);
    (void)put_file(conf, z, strlen(z));
    bn_open(1000, 700, 1.0f, conf);
    sbw_forget(bn_w, old);
    bn_close();
    snprintf(z, sizeof z, "recent.0=%s\n", c);
    CHECK(has(conf, z) && !has(conf, old));
    bn_open(1000, 700, 1.0f, conf);
    sbw_forget(bn_w, c);
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbw_load(bn_w, c, &b) == 0);
    buf_free(&b);
    sbw_forget(bn_w, a); /* not in it */
    bn_close();
    CHECK(has(conf, z));
}

static void test_store(void)
{
    char real[800], link[800], dead[800], shut[800], other[800];
    struct stat st;
    (void)mkdir(TMP, 0755);
    here("real.apt", real, sizeof real);
    here("link.apt", link, sizeof link);
    here("dead.apt", dead, sizeof dead);
    here("new.apt", other, sizeof other);
    here("shut.apt", shut, sizeof shut);
    (void)unlink(link);
    (void)unlink(dead);
    (void)unlink(other);
    (void)chmod(shut, 0644);
    bn_open(1000, 700, 1.0f, "");
    /* a link stays one, the file it leads to is written and keeps its mode */
    (void)put_file(real, "old", 3);
    CHECK(chmod(real, 0600) == 0 && symlink("real.apt", link) == 0);
    CHECK(sbw_store(bn_w, link, "new", 3) == 0);
    CHECK(lstat(link, &st) == 0 && S_ISLNK(st.st_mode));
    CHECK(has(real, "new") && stat(real, &st) == 0 && (st.st_mode & 0777) == 0600);
    /* one that leads to nothing yet */
    CHECK(symlink("new.apt", dead) == 0);
    CHECK(sbw_store(bn_w, dead, "made", 4) == 0);
    CHECK(has(other, "made") && lstat(dead, &st) == 0 && S_ISLNK(st.st_mode));
    /* read-only: refused, as it was, and it says so */
    (void)put_file(shut, "mine", 4);
    CHECK(chmod(shut, 0440) == 0);
    CHECK(sbw_store(bn_w, shut, "yours", 5) != 0);
    bn_frames(3);
    CHECK(bn_sees(bn_fill(T(gui_sweatbox_file_read_only), "shut.apt")));
    CHECK(has(shut, "mine") && stat(shut, &st) == 0 && (st.st_mode & 0777) == 0440);
    /* somebody's file with the name we would take beside it is left alone */
    here("real.apt.new", other, sizeof other);
    (void)put_file(other, "not ours", 8);
    CHECK(sbw_store(bn_w, real, "again", 5) == 0);
    CHECK(has(real, "again") && has(other, "not ours"));
    (void)unlink(other);
    bn_close();
}

/* The button in the session's bar; the chip before the command line has the same word on it. */
/* A grey button of the file dialog: it says why when the mouse rests on it, and above the buttons when it is clicked. */
static void grey_file(const char *label, const char *why)
{
    bn_text x;
    int n = bn_count(label);
    bn_check(n > 0, __FILE__, __LINE__, label);
    if (n == 0)
        return;
    (void)bn_find(label, 1, n - 1, &x);
    bn_move(x.r.x + x.r.w / 2.0f, x.r.y + x.r.h / 2.0f);
    bn_wait(0.3);
    bn_check(bn_count(why) == 0, __FILE__, __LINE__, label);
    bn_wait(0.4);
    bn_check(bn_count(why) == 1, __FILE__, __LINE__, label);
    CHECK(bn_cut_text() == 0);
    if (strcmp(label, T(gui_files_up)) == 0)
        shot("grey-file");
    bn_click(x.r.x + x.r.w / 2.0f, x.r.y + x.r.h / 2.0f);
    bn_move(1.0f, 1.0f);
    bn_wait(0.2);
    bn_check(bn_count(why) == 1, __FILE__, __LINE__, label);
    CHECK(bn_sees(T(gui_sweatbox_desk_scenarios_open))); /* still open */
}

/* An entry of the menu behind "Session". */
static void session_menu(const char *entry)
{
    bn_text x;
    CHECK(bn_find(T(gui_sweatbox_control_session), 1, 0, &x) && x.r.y < 40.0f);
    bn_click(x.r.x + 3.0f, x.r.y + 5.0f);
    CHECK(tab()->menu == MENU_SESSION);
    CHECK(bn_click_on(entry));
    CHECK(tab()->menu == MENU_SHUT);
}

static void open_desk(void)
{
    session_menu(T(gui_sweatbox_desk_nav_sessions));
    CHECK(tab()->desk != DESK_SHUT);
}

static void desk_page(int page)
{
    tab()->desk = page;
    bn_frames(3);
}

/* The mouse goes to the row of a file: what can be done with it comes up there. */
static void on_row(const char *name)
{
    bn_text x;
    CHECK(bn_find(name, 1, 0, &x));
    bn_move(x.r.x + 6.0f, x.r.y + 6.0f);
    bn_frames(2);
}

static int file_there(const char *name)
{
    int i;
    for (i = 0; i < desk_files; i++)
        if (strcmp(desk_file[i].name, name) == 0)
            return 1;
    return 0;
}

/* One of the last lines sent. */
static int said(const char *line)
{
    int i;
    for (i = 1; i <= 4 && i <= desk_sent(); i++)
        if (strcmp(desk_line(-i), line) == 0)
            return 1;
    return 0;
}

static void test_files(void)
{
    char path[900];

    buf b;
    int n;
    (void)mkdir(TMP, 0755);
    buf_init(&b, SBX_FILE_MAX);
    CHECK(sbx_airport_write(desk_apt(0), &b) == 0);
    here("other.airport.json", path, sizeof path);
    (void)put_file(path, (const char *)b.p, b.len);
    buf_free(&b);
    here("two.scenario.json", path, sizeof path);
    (void)put_file(path, SCENARIO, sizeof SCENARIO - 1u);
    here("three.scenario.json", path, sizeof path);
    (void)put_file(path, SCENARIO, sizeof SCENARIO - 1u);
    here("EIZZ busy evening.scenario.json", path, sizeof path); /* somebody else's file has this name */
    (void)put_file(path, SCENARIO, sizeof SCENARIO - 1u);
    here("readme.json", path, sizeof path);
    (void)put_file(path, "{}", 2);

    control(1360, 860, 1.0f, 16);
    desk_file[3].mine = 0;
    desk_tell();
    open_desk();
    shot("desk-sessions");
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    CHECK(bn_sees("Ground practice"));
    bn_click_on(T(gui_sweatbox_desk_nav_scenarios));
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    CHECK(!bn_sees(T(gui_sweatbox_desk_delete)) && bn_count(T(gui_sweatbox_control_hint)) == 0); /* only what one needs here */
    on_row("EIZZ easy");
    CHECK(bn_sees(T(gui_sweatbox_desk_edit)) && bn_sees(T(gui_sweatbox_desk_delete)) && control_in_line());
    /* from a file: chosen, sent and used in one step */
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_desk_from_file))));
    CHECK(bn_sees(T(gui_sweatbox_desk_scenarios_open)));
    here("three.scenario.json", path, sizeof path);
    bn_type(path);
    bn_wait(0.3);
    shot("file-open");
    CHECK(bn_cut_text() == 0);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.8);
    CHECK(file_there("three") && tab()->desk == DESK_SHUT);
    CHECK(said("(put) scenario three") && said("scenario three"));
    /* the same again: it asks; "Keep both" gives it another name */
    open_desk();
    bn_click_on(T(gui_sweatbox_desk_nav_scenarios));
    bn_click_on(bn_ask(T(gui_sweatbox_desk_from_file)));
    bn_type(path);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(bn_sees(T(gui_sweatbox_desk_exists_replace_title)));
    shot("file-replace");
    bn_click_on(T(gui_sweatbox_desk_exists_keep));
    bn_wait(0.8);
    CHECK(file_there("three 2") && said("scenario three 2"));
    /* another operator's file cannot be replaced */
    here("EIZZ busy evening.scenario.json", path, sizeof path);
    if (tab()->desk == DESK_SHUT)
        open_desk();
    bn_click_on(T(gui_sweatbox_desk_nav_scenarios));
    bn_click_on(bn_ask(T(gui_sweatbox_desk_from_file)));
    bn_type(path);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(bn_sees(T(gui_sweatbox_desk_exists_keep_title)) && !bn_sees(T(gui_sweatbox_desk_exists_replace)));
    n = desk_sent();
    bn_chord(GK_ESC, 0);
    CHECK(desk_sent() == n);
    /* what is grey in the dialog says why */
    bn_click_on(bn_ask(T(gui_sweatbox_desk_from_file)));
    bn_click_on(T(gui_files_recent));
    grey_file(T(gui_files_up), T(gui_files_recent_no_up));
    grey_file(T(gui_files_by_time), T(gui_files_recent_no_order));
    grey_file(T(gui_files_open), T(gui_files_need_file));
    bn_chord(GK_ESC, 0);
    /* a file that is something else is not sent */
    bn_click_on(bn_ask(T(gui_sweatbox_desk_from_file)));
    here("other.airport.json", path, sizeof path);
    bn_type(path);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.3);
    CHECK(desk_sent() == n && bn_sees(T(gui_sweatbox_desk_not_scenario)));
    here("two.scenario.json", path, sizeof path);
    /* a scenario; what its author wrote for the instructor is shown */
    tab()->side = SIDE_ADD; /* the form is open, as it is after an airport was loaded: it goes, and the briefing comes */
    bn_click_on(T(gui_sweatbox_desk_nav_scenarios));
    shot("desk-scenarios");
    bn_click_on(bn_ask(T(gui_sweatbox_desk_from_file)));
    bn_type(path);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.8);
    CHECK(strcmp(desk_line(-2), "scenario two") == 0 || strcmp(desk_line(-1), "scenario two") == 0);
    CHECK(tab()->desk == DESK_SHUT && tab()->side == SIDE_AIRCRAFT); /* from the page it was chosen on to the map */
    CHECK(bn_sees("Two in the pattern") && bn_sees("Both ask for taxi at once."));
    shot("briefing");
    CHECK(bn_cut_text() == 0);
    {
        bn_text x, shut;
        int i;
        CHECK(bn_find("Two in the pattern", 1, 0, &x));
        for (i = 0; bn_find("x", 1, i, &shut) && (x.r.y - shut.r.y > 40.0f || x.r.y - shut.r.y < 10.0f); i++) {
        }
        /* it does not lie over an aircraft's panel: it goes with the selection, and comes back after it */
        ctl_select(tab(), desk_ac[0].session, 1);
        bn_frames(2);
        CHECK(!bn_sees("Both ask for taxi at once."));
        ctl_select(tab(), 0, 0);
        bn_frames(2);
        CHECK(bn_sees("Both ask for taxi at once."));
        bn_click(shut.r.x + 3.0f, shut.r.y + 6.0f);
        CHECK(!bn_sees("Both ask for taxi at once."));
        /* read once more, and the exercise begins */
        open_desk();
        bn_click_on(T(gui_sweatbox_desk_sessions_briefing));
        CHECK(tab()->desk == DESK_SHUT && bn_sees("Both ask for taxi at once."));
        desk_session[0].paused = 1;
        desk_tell();
        bn_wait(0.5);
        bn_click_on(T(gui_sweatbox_control_go_on));
        CHECK(strcmp(desk_last(), "un") == 0 && !bn_sees("Both ask for taxi at once."));
        session_menu(T(gui_sweatbox_menu_briefing)); /* and again when it is wanted */
        CHECK(bn_sees("Both ask for taxi at once."));
        session_menu(T(gui_sweatbox_menu_briefing));
        CHECK(!bn_sees("Both ask for taxi at once."));
    }
    /* the arrivals of the scenario land on 10R later on: but while somebody lands on 28R, the next one goes there too */
    bn_click_on(T(gui_sweatbox_control_add));
    bn_click_on(T(gui_sweatbox_add_on_final));
    CHECK(strcmp(tab()->air_to[1], "10R") == 0 && strcmp(tab()->add.runway, "28R") == 0);
    bn_chord(GK_ESC, 0);
    for (n = 0; n < desk_nac; n++) {
        desk_ac[n].st = SBX_ST_PARKED;
        desk_ac[n].on_ground = 1;
        desk_ac[n].runway[0] = '\0';
    }
    desk_tell();
    bn_wait(1.0);
    bn_click_on(T(gui_sweatbox_control_add));
    CHECK(strcmp(tab()->add.runway, "10R") == 0);
    bn_chord(GK_ESC, 0);
    /* deleting asks, and names the file */
    open_desk();
    bn_click_on(T(gui_sweatbox_desk_nav_scenarios));
    n = desk_files;
    on_row("two");
    bn_click_on(T(gui_sweatbox_desk_delete));
    CHECK(bn_sees(T(gui_sweatbox_desk_remove_title)) && bn_sees(bn_fill(T(gui_sweatbox_desk_remove_text), "two")));
    bn_wait(0.5);
    bn_click_on(T(gui_sweatbox_desk_remove_yes));
    bn_wait(0.3);
    CHECK(desk_files == n - 1 && !file_there("two"));
    /* a session is saved under a name, and there it is */
    bn_click_on(T(gui_sweatbox_desk_nav_saved));
    write_in(T(gui_sweatbox_desk_saved_name), 6.0f, "exam 4");
    shot("desk-saved");
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.3);
    CHECK(strcmp(desk_last(), "save exam 4") == 0 && bn_sees("exam 4"));
    bn_click_on(T(gui_sweatbox_desk_nav_settings));
    shot("desk-settings");
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    bn_click_on(T(gui_sweatbox_desk_nav_commands));
    shot("desk-commands");
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    /* what an aircraft on the ground can be told is open, the rest is folded */
    CHECK(bn_sees("taxi PATH [hs POINTS]") && !bn_sees_like("fh HEADING*") && bn_sees(sbx_group_name(SBX_G_NAV, text_lang_now)));
    /* found by its name, by another name of it, and by a word of what it does; the best one is first */
    bn_type("fph");
    bn_frames(2);
    CHECK(bn_sees_like("fph*") && !bn_sees("taxi PATH"));
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("pushback");
    bn_frames(2);
    CHECK(bn_sees_like("push [PATH]*"));
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("qqq");
    bn_frames(2);
    CHECK(bn_says(bn_fill(T(gui_sweatbox_desk_commands_none), "qqq")));
    shot("desk-commands-none");
    bn_chord(GK_ESC, 0); /* takes back what was typed, then closes the page */
    bn_frames(2);
    CHECK(tab()->desk == DESK_COMMANDS && bn_sees("taxi PATH [hs POINTS]"));
    CHECK(bn_click_on("taxi PATH [hs POINTS]"));
    CHECK(strcmp(cmd_line(), "taxi ") == 0 && tab()->desk == DESK_SHUT);
    bn_chord(GK_ESC, 0);
    bn_close();
}

/* From nothing to the first aircraft that moves, by somebody who has never seen the window. */
static void test_first(void)
{
    bn_text x;
    int n;
    bn_open(1360, 800, 1.0f, "");
    desk_reset();
    desk_scene(0);
    desk_current = 0;
    desk_sessions = 0;
    bn_net(SBW_ONLINE, NULL);
    bn_wait(0.5);
    shot("first-start");
    CHECK(bn_sees(T(gui_sweatbox_place_start_title)) && bn_cut_text() == 0 && bn_crossed() == 0);
    n = desk_sent();
    /* the airport in the field: one click, and the form for the first aircraft is there */
    CHECK(bn_find(T(gui_sweatbox_desk_start), 1, 0, &x));
    bn_click(x.r.x + 3.0f, x.r.y + 3.0f);
    CHECK(desk_sent() == n + 1 && strncmp(desk_last(), "airport ", 8) == 0);
    bn_wait(0.6);
    CHECK(tab()->s != NULL && tab()->desk == DESK_SHUT && tab()->side == SIDE_ADD && tab()->add_how == ADD_STAND);
    shot("first-add");
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    /* another airport was used last: the next time it is the first one */
    CHECK(sbw_conf(bn_w, "control.airport")[0] != '\0');
    sbw_conf_set(bn_w, "control.airport", "EICK");
    say("leave");
    bn_wait(0.3);
    CHECK(tab()->s == NULL);
    CHECK(bn_sees("EICK"));
    n = desk_sent();
    bn_key(NK_KEY_ENTER); /* the field has the keyboard */
    CHECK(desk_sent() == n + 1 && strcmp(desk_last(), "airport EICK") == 0);
    bn_close();
    /* a server without any airport: a code is typed, and the server looks for it */
    bn_open(1360, 800, 1.0f, "");
    desk_reset();
    desk_scene(0);
    desk_current = 0;
    desk_sessions = 0;
    desk_files = 0;
    bn_net(SBW_ONLINE, NULL);
    bn_wait(0.5);
    shot("first-no-files");
    CHECK(bn_says(T(gui_sweatbox_place_start_library)) && bn_cut_text() == 0 && bn_crossed() == 0);
    bn_type("eizz");
    bn_wait(0.2);
    shot("first-typed");
    CHECK(bn_sees(T(gui_sweatbox_place_guess)));
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "airport EIZZ") == 0);
    bn_close();
    /* what is no code and no name: nothing is sent, and the button says what is missing */
    bn_open(1360, 800, 1.0f, "");
    desk_reset();
    desk_scene(0);
    desk_sessions = 0;
    desk_current = 0;
    bn_net(SBW_ONLINE, NULL);
    bn_wait(0.5);
    n = desk_sent();
    bn_type("qq qq");
    bn_wait(0.2);
    CHECK(bn_sees(T(gui_sweatbox_place_none)));
    bn_key(NK_KEY_ENTER);
    CHECK(desk_sent() == n && bn_cut_text() == 0);
    bn_close();
}

/* A grey thing with its middle at x, y: what it says when the mouse rests on it, and when it is clicked all the same. */
static int nshot;
static void grey_at(const char *label, float x, float y, const char *why)
{
    int was = desk_sent();
    float end;
    bn_text z;
    bn_move(1.0f, 1.0f);
    sbw_say(bn_w, SBW_NOTE, "-");
    bn_wait(0.1);
    bn_check(!bn_sees(why), __FILE__, __LINE__, label);
    bn_move(x, y);
    bn_wait(0.3);
    bn_check(!bn_sees(why), __FILE__, __LINE__, label); /* not on the way to another one */
    bn_wait(0.4);
    bn_check(bn_sees(why), __FILE__, __LINE__, label);
    CHECK(bn_cut_text() == 0);
    if (nshot < 20) {
        char n[40];
        snprintf(n, sizeof n, "grey-card-%02d", nshot++);
        shot(n);
    }
    bn_click(x, y);
    bn_move(1.0f, 1.0f); /* no card any more: it is said over the command field, on a page without one at its lower edge */
    bn_wait(0.2);
    end = tab()->desk ? 860.0f : 860.0f - 40.0f;
    bn_check(bn_find(why, 0, 0, &z) && z.r.y > end - 32.0f && z.r.y + z.r.h < end, __FILE__, __LINE__, label);
    bn_check(desk_sent() == was, __FILE__, __LINE__, label);
}

static void grey(const char *label, int nth, const char *why)
{
    bn_text x;
    int n = bn_count(label);
    nth = nth < 0 ? n - 1 : nth;
    bn_check(nth >= 0 && nth < n, __FILE__, __LINE__, label);
    if (nth >= 0 && nth < n && bn_find(label, 1, nth, &x))
        grey_at(label, x.r.x + x.r.w / 2.0f, x.r.y + x.r.h / 2.0f, why);
}

static void test_grey(void)
{
    bn_text x;
    control(1360, 860, 1.0f, 16);
    desk_session[0].rewind_s = 0;
    desk_tell();
    bn_wait(0.5);
    grey(bn_fill(T(gui_sweatbox_control_back), 30), -1, T(gui_sweatbox_off_back));
    grey(T(gui_sweatbox_control_send), -1, T(gui_sweatbox_off_line));
    bn_click_on("EIN12A"); /* on the ground */
    bn_wait(0.5);
    CHECK(!bn_sees(T(gui_sweatbox_aircraft_altitude))); /* what makes no sense there is not there */
    bn_click_on("EIXYZ");
    bn_wait(0.5);
    CHECK(bn_find(T(gui_sweatbox_aircraft_heading), 1, 0, &x));
    bn_click(x.r.x + 12.0f, x.r.y + 24.0f);
    bn_wait(0.5);
    grey(T(gui_sweatbox_aircraft_right), -1, T(gui_sweatbox_off_heading));
    shot("grey");
    bn_chord(GK_ESC, 0);
    /* adding */
    bn_click_on(T(gui_sweatbox_control_add));
    bn_click_on(T(gui_sweatbox_add_inbound));
    bn_click_on(T(gui_sweatbox_add_more));
    write_right(T(gui_sweatbox_add_altitude), "1");
    bn_key(NK_KEY_BACKSPACE);
    shot("grey-add");
    grey(T(gui_sweatbox_add_add), -1, T(gui_sweatbox_off_altitude));
    bn_chord(GK_ESC, 0);
    /* files and settings */
    bn_chord('D', GK_MOD_CMD);
    bn_click_on(T(gui_sweatbox_desk_nav_scenarios));
    desk_file[3].mine = 0;
    desk_tell();
    bn_wait(0.5);
    on_row("EIZZ busy evening");
    grey(T(gui_sweatbox_desk_delete), 0, /* somebody else's */
         T(gui_sweatbox_off_owner));
    bn_click_on(T(gui_sweatbox_desk_nav_saved));
    grey(T(gui_sweatbox_desk_saved_save), -1, T(gui_sweatbox_off_name));
    write_in(T(gui_sweatbox_desk_saved_name), 6.0f, ".x/y");
    grey(T(gui_sweatbox_desk_saved_save), -1, T(gui_sweatbox_off_bad_name));
    bn_click_on(T(gui_sweatbox_desk_nav_settings));
    CHECK(bn_count(T(gui_sweatbox_desk_settings_set)) == 0); /* nothing was changed: there is nothing to set */
    /* another operator's session: to watch */
    desk_session[0].mine = 0;
    desk_tell();
    bn_wait(0.3);
    grey(tab()->freq, -1, T(gui_sweatbox_off_watch));
    grey(T(gui_sweatbox_desk_settings_spacing), -1, T(gui_sweatbox_off_watch));
    shot("grey-settings");
    bn_click_on(T(gui_sweatbox_desk_nav_scenarios));
    grey(T(gui_sweatbox_desk_use), -1, T(gui_sweatbox_off_watch));
    bn_click_on(T(gui_sweatbox_desk_nav_back));
    bn_wait(0.3);
    grey(T(gui_sweatbox_control_pause), -1, T(gui_sweatbox_off_watch));
    shot("grey-watch");
    /* no aircraft */
    desk_session[0].mine = 1;
    desk_session[0].waiting = 0;
    desk_nac = 0;
    desk_scene(0);
    desk_session[0].waiting = 0;
    desk_tell();
    bn_wait(0.5);
    open_desk();
    grey(bn_ask(T(gui_sweatbox_desk_sessions_delete_all)), -1, T(gui_sweatbox_off_empty));
    /* none joined: nothing that needs one is there at all */
    desk_current = 0;
    desk_tell();
    bn_wait(0.5);
    desk_page(DESK_SAVED);
    CHECK(tab()->desk == DESK_SAVED && bn_count(T(gui_sweatbox_desk_saved_save)) == 0 && bn_sees(T(gui_sweatbox_desk_saved_go_on)));
    shot("grey-none");
    bn_close();
}

/* What takes several steps goes on while an editor is in front, and leaves the user there. */
static void test_away(void)
{
    char path[900];
    bn_text row, x;
    int i;
    (void)mkdir(TMP, 0755);
    here("away.scenario.json", path, sizeof path);
    (void)put_file(path, SCENARIO, sizeof SCENARIO - 1u);

    /* sent, then used */
    control(1360, 860, 1.0f, 6);
    open_desk();
    bn_click_on(T(gui_sweatbox_desk_nav_scenarios));
    bn_click_on(bn_ask(T(gui_sweatbox_desk_from_file)));
    bn_type(path);
    desk_hold = 1;
    bn_key(NK_KEY_ENTER);
    bn_chord('3', GK_MOD_CMD);
    CHECK(sbw_tab_shown(bn_w) == SBW_AIRPORT && strcmp(desk_last(), "scenario away") != 0);
    desk_hold = 0;
    bn_wait(0.5);
    CHECK(said("(put) scenario away") && said("scenario away"));
    CHECK(sbw_tab_shown(bn_w) == SBW_AIRPORT);
    /* refused: it is said where the user is, and still there on the way back */
    bn_control();
    bn_wait(0.2);
    desk_hold = 1;
    ctl_write(tab(), "add i l j -EIDW10099 b738");
    bn_wait(0.1);
    desk_refuse("add", "There is no room for another aircraft.");
    bn_key(NK_KEY_ENTER);
    bn_chord('3', GK_MOD_CMD);
    desk_hold = 0;
    bn_wait(0.3);
    CHECK(bn_sees("There is no room for another aircraft."));
    bn_control();
    CHECK(tab()->toast_on && bn_sees("There is no room for another aircraft."));
    desk_refuse("", "");
    /* fetched for an editor: it opens when the user is back, not over what they do */
    if (tab()->desk == DESK_SHUT)
        open_desk();
    bn_click_on(T(gui_sweatbox_desk_nav_scenarios));
    desk_hold = 1;
    on_row("away");
    CHECK(bn_find("away", 1, 0, &row));
    for (i = 0; bn_find(T(gui_sweatbox_desk_edit), 1, i, &x) && (x.r.y < row.r.y - 15.0f || x.r.y > row.r.y + 25.0f); i++) {
    }
    bn_click(x.r.x + 5.0f, x.r.y + 5.0f);
    bn_chord('3', GK_MOD_CMD);
    desk_hold = 0;
    bn_wait(0.5);
    CHECK(sbw_tab_shown(bn_w) == SBW_AIRPORT);
    bn_chord('1', GK_MOD_CMD);
    bn_wait(0.2);
    CHECK(sbw_tab_shown(bn_w) == SBW_SCENARIO);
    /* the way back lies where "Pause" is then: neither the click nor a second one is for that */
    i = desk_sent();
    CHECK(bn_find(T(gui_sweatbox_tab_control), 1, 0, &x) && x.r.y < 40.0f);
    bn_click(x.r.x + 5.0f, x.r.y + 5.0f);
    bn_click(x.r.x + 5.0f, x.r.y + 5.0f);
    CHECK(sbw_tab_shown(bn_w) == SBW_CONTROL && desk_sent() == i);
    bn_wait(0.6);
    bn_click(x.r.x + 5.0f, x.r.y + 5.0f);
    CHECK(desk_sent() == i + 1);
    bn_close();
}

/* Where an aircraft is drawn while the server says it once a second, now and then late: it glides,
 * never backwards, never by leaps; paused it stands; put elsewhere it is there at once. */
static void test_glide(void)
{
    const double KT = 160.0, FT_S = KT * 6076.12 / 3600.0;
    static const double late[] = {0.0, 0.15, -0.1, 0.3, 0.0, 0.05, -0.2, 0.1}; /* sent */
    static const double old[] = {0.0, 0.1, 0.4, 0.0, 0.05, 0.35, 0.1, 0.0};     /* on its way */
    v2_sbx_aircraft *a;
    const ctl_pose *p;
    sbx_pt from = desk_at(0, 0), was, stood;
    double t0, east = 0.0, next, most = 0.0, least = 1e9;
    int k, n = 0;
    control(1360, 860, 1.0f, 16);
    a = desk_find("EIXYZ");
    CHECK(a != NULL);
    if (a == NULL)
        return;
    a->on_ground = 0;
    a->gs_kt = (uint32_t)KT;
    a->track = 90;
    a->vs_fpm = 0;
    a->lat_e7 = (int32_t)lround(from.lat * 1e7);
    a->lon_e7 = (int32_t)lround(from.lon * 1e7);
    desk_tell();
    bn_wait(1.0);
    t0 = bn_now;
    a->lat_e7 += 1; /* a word at t0: it is at the beginning */
    desk_tell();
    bn_frames(1);
    p = ctl_pose_of(tab(), a->session);
    CHECK(p != NULL);
    was = p->at;
    next = 1.0;
    for (k = 0; k < 60 * 10; k++) {
        double step, t = bn_now - t0;
        if (t >= next + late[n % 8]) {
            sbx_pt q = desk_at((t - old[n % 8]) * FT_S, 0);
            a->lon_e7 = (int32_t)lround(q.lon * 1e7);
            desk_tell();
            n++;
            next += 1.0;
        }
        bn_frames(1);
        p = ctl_pose_of(tab(), a->session);
        step = sbx_dist_nm(was, p->at) * 6076.12 * (p->at.lon >= was.lon ? 1.0 : -1.0);
        if (k > 60) {
            most = step > most ? step : most;
            least = step < least ? step : least;
        }
        was = p->at;
    }
    east = sbx_dist_nm(from, was) * 6076.12;
    printf("gliding at %.1f ft a frame: %.1f to %.1f\n", FT_S / 60.0, least, most);
    CHECK(n >= 8);
    CHECK(least > 0.0 && most < 2.0 * FT_S / 60.0);
    CHECK(fabs(east - (bn_now - t0) * FT_S) < 0.45 * FT_S);
    /* paused: it stands where it was, and goes on from there */
    desk_session[0].paused = 1;
    desk_tell();
    bn_wait(4.0); /* what was still to be made good */
    stood = ctl_pose_of(tab(), a->session)->at;
    CHECK(sbx_dist_nm(was, stood) * 6076.12 < 0.45 * FT_S);
    bn_wait(3.0);
    CHECK(sbx_dist_nm(stood, ctl_pose_of(tab(), a->session)->at) * 6076.12 < 0.1);
    /* no word for long: it does not fly away */
    desk_session[0].paused = 0;
    desk_tell();
    bn_wait(20.0);
    CHECK(sbx_dist_nm(stood, ctl_pose_of(tab(), a->session)->at) * 6076.12 < 2.5 * FT_S);
    /* moved by hand: at once */
    stood = desk_at(-9000, 4000);
    a->lat_e7 = (int32_t)lround(stood.lat * 1e7);
    a->lon_e7 = (int32_t)lround(stood.lon * 1e7);
    desk_tell();
    bn_frames(2);
    CHECK(sbx_dist_nm(stood, ctl_pose_of(tab(), a->session)->at) * 6076.12 < 30.0);
    bn_close();
}

/* A server that says how it moves: a turn at three degrees a second is drawn as one, frame by frame, though each word of it
 * is a second after the last and comes late; and nothing is drawn anew for one that stands. */
static void test_turn(void)
{
    const double DPS = 3.0, R = 210.0 * 6076.12 / 3600.0 / (DPS * 3.14159265358979 / 180.0); /* 210 knots, ft */
    static const double late[] = {0.0, 0.25, 0.1, 0.3, 0.0, 0.05, 0.2, 0.1};
    v2_sbx_aircraft *a, say;
    const ctl_pose *p;
    double t0, next = 0.0, sent = -1.0, was = 0.0, least = 1e9, most = 0.0, off = 0.0;
    int k, n = 0;
    control(1360, 860, 1.0f, 16);
    a = desk_find("EIXYZ");
    CHECK(a != NULL);
    if (a == NULL)
        return;
    t0 = bn_now;
    memset(&say, 0, sizeof say);
    for (k = 0; k < 60 * 12; k++) {
        double t = bn_now - t0, h;
        if (t >= next) { /* the server's word: how it is now */
            v2_motion m;
            double x = R * (1.0 - cos(DPS * t * 3.14159265358979 / 180.0)), y = R * sin(DPS * t * 3.14159265358979 / 180.0);
            sbx_pt q = desk_at(x, y);
            memset(&m, 0, sizeof m);
            h = DPS * t;
            m.t0 = desk_net_ms();
            m.hdg = (uint16_t)(h * 65536.0 / 360.0);
            m.alt = 91440;
            m.vn = (int32_t)(210.0 * 51.4444 * cos(h * 3.14159265358979 / 180.0));
            m.ve = (int32_t)(210.0 * 51.4444 * sin(h * 3.14159265358979 / 180.0));
            m.yaw_rate = (int32_t)(DPS * 524288.0 / 360.0);
            say = *a;
            say.on_ground = 0;
            say.lat_e7 = (int32_t)lround(q.lat * 1e7);
            say.lon_e7 = (int32_t)lround(q.lon * 1e7);
            say.gs_kt = 210;
            say.track = (uint32_t)(h + 0.5);
            say.hdg = (uint32_t)(h + 5.5);
            v2_sbx_motion_put(&say, &m);
            sent = t + late[n++ % 8];
            next += 1.0;
        }
        if (sent >= 0.0 && t >= sent) { /* and there it is */
            *a = say;
            desk_tell();
            sent = -1.0;
        }
        bn_frames(1);
        p = ctl_pose_of(tab(), a->session);
        if (p == NULL || !p->told)
            continue;
        t = bn_now - t0;
        if (k > 90) {
            sbx_pt q = desk_at(R * (1.0 - cos(DPS * t * 3.14159265358979 / 180.0)), R * sin(DPS * t * 3.14159265358979 / 180.0));
            double d = sbx_angle(was, p->dir);
            least = fmin(least, d);
            most = fmax(most, d);
            off = fmax(off, sbx_dist_ft(p->at, q));
        }
        was = p->dir;
    }
    printf("turning at %.3f degrees a frame: %.3f to %.3f, at most %.1f ft off\n", DPS / 60.0, least, most, off);
    CHECK(n >= 11);
    CHECK(least > 0.8 * DPS / 60.0 && most < 1.25 * DPS / 60.0);
    CHECK(off < 12.0); /* a frame of it is 6 ft */
    { /* the connection is gone for good: it flies on for two seconds and stands, and is not back where it was */
        sbx_pt at = ctl_pose_of(tab(), a->session)->at;
        bn_net(SBW_FAILED, "");
        bn_frames(1);
        p = ctl_pose_of(tab(), a->session);
        CHECK(p == NULL || sbx_dist_ft(p->at, at) < 24.0);
        bn_wait(10.0);
        p = ctl_pose_of(tab(), a->session);
        CHECK(p == NULL || sbx_dist_ft(p->at, at) < 2.2 * 210.0 * 6076.12 / 3600.0);
    }
    bn_close();
}

/* What the settings page changes, each with the command it shows. */
static void test_settings(void)
{
    bn_text x;
    control(1360, 860, 1.0f, 6);
    open_desk();
    bn_click_on(T(gui_sweatbox_desk_nav_settings));
    CHECK(bn_find(T(gui_sweatbox_desk_settings_spacing), 1, 0, &x));
    bn_click(x.r.x + 760.0f - 9.0f, x.r.y + 10.0f); /* the check mark, or anywhere on its row */
    CHECK(strcmp(desk_last(), "spacing off") == 0);
    bn_wait(0.3);
    bn_click(x.r.x + 40.0f, x.r.y + 10.0f);
    CHECK(strcmp(desk_last(), "spacing on") == 0);
    /* a field has what is set, and its button is there once that is changed */
    CHECK(tab()->taxi_kt[0] == '\0' && bn_sees(T(gui_sweatbox_desk_settings_taxi_speed_usual)) && bn_count(T(gui_sweatbox_desk_settings_set)) == 0);
    write_setting(T(gui_sweatbox_desk_settings_taxi_speed), "20");
    shot("settings-changed");
    CHECK(bn_click_on(T(gui_sweatbox_desk_settings_set)));
    CHECK(strcmp(desk_last(), "taxispeed 20") == 0);
    bn_wait(0.3);
    CHECK(strcmp(tab()->taxi_kt, "20") == 0 && bn_count(T(gui_sweatbox_desk_settings_set)) == 0);
    write_setting(T(gui_sweatbox_desk_settings_taxi_speed), "2");
    bn_key(NK_KEY_BACKSPACE); /* empty: the usual speeds again */
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "taxispeed normal") == 0);
    bn_wait(0.3);
    write_setting(T(gui_sweatbox_desk_settings_frequency), "123.450");
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(desk_last(), "freq 123.450") == 0);
    /* another instructor changes it: the field shows that */
    desk_session[0].freq_khz = 121950;
    desk_tell();
    bn_wait(0.5);
    CHECK(strcmp(tab()->freq, "121.950") == 0);
    write_setting(T(gui_sweatbox_desk_settings_allow_name), "eick_i_twr");
    CHECK(bn_click_on(T(gui_sweatbox_desk_settings_allow)));
    CHECK(strcmp(desk_last(), "allow eick_i_twr") == 0 && tab()->allow[0] == '\0');
    /* what is refused is said on the page */
    desk_refuse("freq", "A frequency is 118.000 to 136.990.");
    write_setting(T(gui_sweatbox_desk_settings_frequency), "99");
    bn_key(NK_KEY_ENTER);
    bn_wait(0.3);
    CHECK(bn_says("A frequency is 118.000 to 136.990."));
    shot("settings-refused");
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    bn_chord(GK_ESC, 0);
    bn_frames(2);
    CHECK(!bn_says("A frequency is 118.000 to 136.990.") && tab()->desk == DESK_SETTINGS);
    desk_refuse("", "");
    /* leaving and closing */
    bn_click_on(T(gui_sweatbox_desk_nav_sessions));
    /* all aircraft away: asked first, and Esc is no */
    {
        int n = desk_sent();
        bn_click_on(bn_ask(T(gui_sweatbox_desk_sessions_delete_all)));
        CHECK(bn_sees(T(gui_sweatbox_desk_sessions_delete_title)));
        shot("delete-all");
        bn_chord(GK_ESC, 0);
        CHECK(desk_sent() == n && !bn_sees(T(gui_sweatbox_desk_sessions_delete_title)));
        bn_click_on(bn_ask(T(gui_sweatbox_desk_sessions_delete_all)));
        bn_wait(0.5);
        bn_click_on(T(gui_sweatbox_desk_sessions_delete_yes));
        CHECK(strcmp(desk_last(), "delall") == 0);
        bn_wait(0.3);
    }
    bn_click_on(bn_ask(T(gui_sweatbox_desk_sessions_close)));
    CHECK(bn_sees(T(gui_sweatbox_desk_sessions_close_title)));
    bn_wait(0.5);
    bn_click_on(T(gui_sweatbox_desk_sessions_close_yes));
    bn_wait(0.5);
    CHECK(strcmp(desk_last(), "close") == 0);
    CHECK(tab()->s == NULL && bn_sees("Ground practice"));
    shot("desk-none");
    bn_click_on(T(gui_sweatbox_desk_sessions_join));
    CHECK(strcmp(desk_last(), "join 2") == 0);
    bn_wait(0.5);
    CHECK(tab()->s != NULL && tab()->desk == DESK_SHUT);
    shot("joined-others");
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    bn_close();
}

/* ---- every state, at every size and scale ---- */

static void st_plain(void) {}
static void pick(const char *cs) { ctl_select(tab(), desk_find(cs)->session, 1); }
static void st_holding(void) { pick("EIN12A"); }
static void st_downwind(void) { pick("EIABC"); }
static void st_flying(void) { pick("EIXYZ"); }
static void st_taxi(void)
{
    pick("SAS1Q");
    bn_wait(0.6);
    bn_type("taxi k a");
}
static void st_add(void) { bn_click_on(T(gui_sweatbox_control_add)); }
static void st_add_in(void)
{
    bn_click_on(T(gui_sweatbox_control_add));
    bn_click_on(T(gui_sweatbox_add_inbound));
}
static void st_sessions(void) { desk_page(DESK_SESSIONS); }
static void st_places(void)
{
    bn_chord('K', GK_MOD_CMD);
    bn_type("ei");
}
static void st_scenarios(void) { desk_page(DESK_SCENARIOS); }
static void st_saved(void) { desk_page(DESK_SAVED); }
static void st_settings(void) { desk_page(DESK_SETTINGS); }
static void st_commands(void) { desk_page(DESK_COMMANDS); }
static void st_help(void) { bn_chord(GK_F1, 0); }
static void st_offers(void) { bn_type("c"); }
static void st_error(void)
{
    pick("EIN12A");
    desk_refuse("cto", "No, the runway is not clear: EIN45P is lined up on it, and KLM93B is on a final of two miles behind it.");
    bn_type("cto 270");
    bn_key(NK_KEY_ENTER);
}
static void st_question(void)
{
    desk_page(DESK_SESSIONS);
    bn_click_on(bn_ask(T(gui_sweatbox_desk_sessions_delete_all)));
}
static void st_file(void)
{
    desk_page(DESK_SCENARIOS);
    bn_click_on(bn_ask(T(gui_sweatbox_desk_from_file)));
}
static void st_lost(void) { bn_net(SBW_LOST, "The server does not answer."); }

/* ... and what a click does there: a button can be seen and yet lie under something. */
static int sends(const char *label, const char *line)
{
    int n = desk_sent();
    return bn_click_on(label) && desk_sent() == n + 1 && strcmp(desk_last(), line) == 0;
}
static int do_plain(void) { return bn_click_on("EIN45P") && tab()->sel == desk_find("EIN45P")->session; }
static int do_holding(void) { return sends(T(gui_sweatbox_action_line_up), "EIN12A: pos"); }
static int do_downwind(void) { return sends(T(gui_sweatbox_action_extend_downwind), "EIABC: ext"); }
static int do_flying(void) { return sends(T(gui_sweatbox_action_circle_left), "EIXYZ: orbit l"); }
static int do_taxi(void) { return sends(T(gui_sweatbox_control_send), "SAS1Q: taxi k a"); }
static int do_add(void) { return bn_click_on(T(gui_sweatbox_add_on_final)) && bn_sees(T(gui_sweatbox_add_distance)); }
static int do_add_in(void) { return sends(T(gui_sweatbox_add_add), "add i l j -360 20 6000"); }
static int do_sessions(void) { return sends(T(gui_sweatbox_desk_sessions_join), "join 2"); }
static int do_places(void) { return sends("EICK", "airport EICK"); }
static int do_scenarios(void) { return bn_click_on(bn_ask(T(gui_sweatbox_desk_from_file))) && bn_sees(T(gui_sweatbox_desk_scenarios_open)); }
static int do_saved(void) { return bn_click_on(T(gui_sweatbox_desk_nav_back)) && tab()->desk == DESK_SHUT; }
static int do_settings(void)
{
    bn_text x;
    int n = desk_sent();
    if (!bn_find(T(gui_sweatbox_desk_settings_spacing), 1, 0, &x))
        return 0;
    bn_click(x.r.x + 20.0f, x.r.y + 10.0f);
    return desk_sent() == n + 1 && strcmp(desk_last(), "spacing off") == 0;
}
static int do_commands(void) { return bn_click_on("taxi PATH [hs POINTS]") && strcmp(cmd_line(), "taxi ") == 0; }
static int do_help(void)
{
    bn_click(4.0f, 300.0f); /* beside it */
    bn_wait(0.2);
    return !bn_sees(T(gui_sweatbox_help_help));
}
static int do_offers(void)
{
    bn_text x;
    return bn_find("cto", 0, 0, &x) && (bn_click(x.r.x + 3.0f, x.r.y + 6.0f), strncmp(cmd_line(), "cto", 3) == 0);
}
static int do_error(void)
{
    const int n = desk_sent();
    if (strcmp(cmd_line(), "cto 270") != 0) /* back to be corrected */
        return 0;
    bn_key(NK_KEY_RIGHT);
    bn_key(NK_KEY_BACKSPACE);
    bn_type("5");
    bn_key(NK_KEY_ENTER);
    return desk_sent() == n + 1 && strcmp(desk_last(), "EIN12A: cto 275") == 0;
}
static int do_question(void) { return sends(T(gui_sweatbox_desk_sessions_delete_yes), "delall"); }
static int do_file(void) { return bn_click_on(T(gui_files_cancel)) && !bn_sees(T(gui_sweatbox_desk_scenarios_open)); }
static int do_lost(void)
{
    int n = desk_sent();
    bn_click_on(T(gui_sweatbox_control_go_on));
    return desk_sent() == n;
}

static void test_sizes(void)
{
    static const struct {
        int w, h;
        float s;
    } size[] = {{900, 560, 1.0f}, {900, 560, 2.0f}, {1000, 620, 1.5f}, {1360, 860, 1.0f}, {1920, 1080, 1.0f}};
    static const struct {
        const char *name;
        void (*go)(void);
        int (*then)(void);
    } state[] = {{"plain", st_plain, do_plain},
                 {"holding", st_holding, do_holding},
                 {"downwind", st_downwind, do_downwind},
                 {"flying", st_flying, do_flying},
                 {"taxi", st_taxi, do_taxi},
                 {"add", st_add, do_add},
                 {"add-in", st_add_in, do_add_in},
                 {"sessions", st_sessions, do_sessions},
                 {"places", st_places, do_places},
                 {"scenarios", st_scenarios, do_scenarios},
                 {"saved", st_saved, do_saved},
                 {"settings", st_settings, do_settings},
                 {"commands", st_commands, do_commands},
                 {"help", st_help, do_help},
                 {"offers", st_offers, do_offers},
                 {"error", st_error, do_error},
                 {"question", st_question, do_question},
                 {"file", st_file, do_file},
                 {"lost", st_lost, do_lost}};
    char z[80];
    size_t i, k;
    for (i = 0; i < sizeof size / sizeof size[0]; i++)
        for (k = 0; k < sizeof state / sizeof state[0]; k++) {
            int fails = bn_fails;
            control(size[i].w, size[i].h, size[i].s, 24);
            desk_session[0].paused = 1;
            desk_tell();
            bn_wait(0.3);
            state[k].go();
            bn_move(-10.0f, -10.0f);
            bn_wait(0.8);
            snprintf(z, sizeof z, "%dx%d@%g-%s", size[i].w, size[i].h, (double)size[i].s, state[k].name);
            shot(z);
            CHECK(bn_cut_text() == 0);
            CHECK(bn_crossed() == 0);
            if (state[k].go != st_offers && state[k].go != st_taxi && state[k].go != st_file && state[k].go != st_error &&
                state[k].go != st_commands && state[k].go != st_places)
                CHECK(still() == (state[k].go != st_lost)); /* the others have a cursor that blinks, or a message that goes */
            CHECK(state[k].then());
            if (bn_fails > fails)
                printf("  in %s\n", z);
            bn_close();
        }
}

/* Names as long as they can be, everywhere. */
static void test_long(void)
{
    static const char WIDE[] = "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW"
                               "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW";
    int i, page;
    control(900, 560, 1.0f, 16);
    gw_copy(desk_session[0].name, sizeof desk_session[0].name, WIDE);
    gw_copy(desk_session[0].airport, sizeof desk_session[0].airport, WIDE);
    gw_copy(desk_session[0].operators, sizeof desk_session[0].operators, WIDE);
    desk_session[0].elapsed_s = 359999;
    desk_session[0].arrivals = desk_session[0].departures = 9999;
    for (i = 0; i < desk_nac; i++) {
        v2_sbx_aircraft *a = &desk_ac[i];
        gw_copy(a->callsign, sizeof a->callsign, WIDE);
        a->callsign[8] = (char)('A' + i / 26);
        a->callsign[9] = (char)('A' + i % 26);
        gw_copy(a->type, sizeof a->type, WIDE);
        gw_copy(a->status, sizeof a->status, WIDE);
        gw_copy(a->todo, sizeof a->todo, WIDE);
        gw_copy(a->route, sizeof a->route, WIDE);
        gw_copy(a->remarks, sizeof a->remarks, WIDE);
        gw_copy(a->dep, sizeof a->dep, WIDE);
        gw_copy(a->arr, sizeof a->arr, WIDE);
        a->alt_ft = 60000;
        a->gs_kt = 999;
    }
    for (i = 0; i < desk_files; i++) {
        gw_copy(desk_file[i].name, sizeof desk_file[i].name, WIDE);
        desk_file[i].name[0] = (char)('A' + i);
        gw_copy(desk_file[i].owner, sizeof desk_file[i].owner, WIDE);
    }
    desk_say(V2_SBX_R_REPORT, desk_ac[3].session, WIDE);
    desk_tell();
    bn_wait(0.5);
    shot("long");
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    for (i = 0; i < 4; i++) {
        ctl_select(tab(), desk_ac[i * 4].session, 1);
        bn_wait(0.4);
        CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
        if (i == 1)
            shot("long-one");
    }
    for (page = DESK_SESSIONS; page <= DESK_COMMANDS; page++) {
        desk_page(page);
        CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
        if (page == DESK_SCENARIOS)
            shot("long-files");
    }
    bn_close();
}

/* As many aircraft as there can be, and a window made small while it is used. */
static void test_many(void)
{
    clock_t from;
    double ms;
    int i, w;
    control(1360, 860, 1.0f, DESK_AC);
    CHECK(tab()->list.n == DESK_AC && tab()->npose == DESK_AC);
    shot("many");
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    from = clock();
    for (i = 0; i < 60; i++) {
        if (i % 20 == 0)
            desk_tell();
        bn_frames(1);
    }
    ms = 1000.0 * (double)(clock() - from) / CLOCKS_PER_SEC / 60.0;
    printf("500 aircraft: %.2f ms of processor time a frame\n", ms);
    CHECK(ms < 60.0); /* with room for checked builds; 16 ms is what a frame has */
    bn_click_on(T(gui_sweatbox_map_fit_all));
    bn_wait(0.6);
    shot("many-all");
    ctl_select(tab(), desk_ac[437].session, 1); /* far down the list: it is brought into view */
    bn_wait(0.5);
    CHECK(bn_count(desk_ac[437].callsign) >= 2);
    for (w = 1360; w >= 300; w -= 53) { /* smaller than the window lets itself be made */
        bn_resize(w, w * 5 / 8);
        CHECK(tab()->sel == desk_ac[437].session);
    }
    shot("tiny");
    bn_resize(1360, 860);
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    bn_close();
}

/* Four frames a second, and somebody who does not wait for them. */
static void test_slow(void)
{
    int n;
    bn_text x, y, z;
    control(1360, 860, 1.0f, 16);
    bn_frame_s(0.25);
    bn_wait(1.0);
    n = desk_sent();
    CHECK(bn_find("EIN12A", 1, bn_count("EIN12A") - 1, &x)); /* of those that wait */
    bn_rush(1);
    bn_click(x.r.x + 5.0f, x.r.y + 5.0f);
    bn_type("sq 4321");
    bn_key(NK_KEY_ENTER);
    bn_type("say short of the runway");
    bn_key(NK_KEY_ENTER);
    bn_chord('P', GK_MOD_CMD);
    bn_type("hold");
    bn_key(NK_KEY_BACKSPACE);
    bn_rush(0);
    CHECK(desk_sent() == n + 3);
    CHECK(strcmp(desk_line(n), "EIN12A: sq 4321") == 0);
    CHECK(strcmp(desk_line(n + 1), "EIN12A: say short of the runway") == 0);
    CHECK(strcmp(desk_line(n + 2), "p") == 0);
    CHECK(strcmp(cmd_line(), "hol") == 0);
    bn_chord(GK_ESC, 0);
    bn_chord(GK_ESC, 0);
    if (tab()->sel == 0)
        bn_click_on("EIN12A");
    /* a button that begins a line, and the rest of it typed at once */
    bn_wait(1.0);
    CHECK(bn_find(bn_ask(T(gui_sweatbox_action_taxi_other)), 1, 0, &y));
    bn_rush(1);
    bn_click(y.r.x + 3.0f, y.r.y + 5.0f);
    bn_type("k a g hs 1");
    bn_rush(0);
    CHECK(strcmp(cmd_line(), "taxi k a g hs 1") == 0);
    bn_chord(GK_ESC, 0);
    bn_chord(GK_ESC, 0);
    CHECK(cmd_line()[0] == '\0');
    /* two buttons one after the other, faster than a frame */
    bn_wait(1.0);
    n = desk_sent();
    CHECK(bn_find(T(gui_sweatbox_action_line_up), 1, 0, &y) && bn_find(take_off("EIN12A"), 1, 0, &z));
    bn_rush(1);
    bn_click(y.r.x + 3.0f, y.r.y + 5.0f);
    bn_click(z.r.x + 3.0f, z.r.y + 5.0f);
    bn_rush(0);
    CHECK(desk_sent() == n + 2 && strcmp(desk_line(n), "EIN12A: pos") == 0 && strcmp(desk_line(n + 1), "EIN12A: cto") == 0);
    bn_close();
}

static void nothing(void *ud, int a) { *(int *)ud = a; }

/* A question with a long text: the buttons are always in view. */
static void test_question(void)
{
    static const struct {
        int w, h;
        float scale;
    } SIZE[] = {{1000, 700, 1.0f}, {1000, 700, 2.0f}, {900, 560, 1.0f}};
    char z[9000];
    size_t i, k, n = 0;
    for (k = 0; k < 3; k++) {
        int got = -2;
        sbw_question q;
        bn_text a, b, c;
        bn_open(SIZE[k].w, SIZE[k].h, SIZE[k].scale, "");
        for (i = 0, n = 0; i < (k == 2 ? 300u : 40u); i++)
            n += (size_t)snprintf(z + n, sizeof z - n, "%sEIN%03dA: the remarks", i ? "\n" : "", (int)i);
        memset(&q, 0, sizeof q);
        q.title = "Export for TWRTrainer?";
        q.text = z;
        q.answer[0] = "Export";
        q.answer[1] = "Cancel";
        q.danger = -1;
        q.done = nothing;
        q.ud = &got;
        sbw_ask(bn_w, &q);
        bn_wait(0.5);
        CHECK(bn_find("Export for TWRTrainer?", 1, 0, &c) && c.r.y > 0);
        CHECK(bn_find("Export", 1, 0, &a) && a.r.y + a.r.h < (float)SIZE[k].h - 20.0f);
        CHECK(bn_find("Cancel", 1, 0, &b) && b.r.y + b.r.h < (float)SIZE[k].h - 20.0f);
        CHECK(bn_sees("EIN000A") && !bn_sees("EIN039A"));
        shot(k == 1 ? "question-2x" : k == 2 ? "question-cut" : "question");
        for (i = 0; i < 12; i++)
            bn_key(NK_KEY_SCROLL_DOWN);
        CHECK(!bn_sees("EIN000A"));
        if (k == 2) { /* 300 lines: how many are left out */
            int more = 300;
            while (more > 0 && !bn_sees(bn_fill(TN(gui_sweatbox_question_more, more), more)))
                more--;
            CHECK(more > 0);
        } else
            CHECK(bn_sees("EIN039A"));
        for (i = 0; i < 12; i++)
            bn_key(NK_KEY_SCROLL_UP);
        CHECK(bn_sees("EIN000A"));
        bn_move((float)SIZE[k].w / 2.0f, (float)SIZE[k].h / 2.0f);
        for (i = 0; i < 40; i++)
            bn_wheel(-3.0f);
        CHECK(!bn_sees("EIN000A"));
        CHECK(bn_click_on(k == 1 ? "Cancel" : "Export"));
        CHECK(got == (k == 1 ? 1 : 0));
        CHECK(!bn_sees("Export for TWRTrainer?"));
        bn_close();
    }
}

static char home[64];
static void home_gone(void) { (void)rmdir(home); } /* a test that left something there keeps it */

static void control_ways(void)
{
    test_canvas();
    test_ends();
    test_flight();
    test_ways();
    test_signs();
}

static void control_tab(void)
{
    test_dir();
    test_two_windows();
    test_store();
    test_control();
    test_row();
    test_final();
    test_numbers();
    test_errors();
    test_keys();
    test_list();
    test_gone();
    test_states();
    test_add();
    test_add_selects();
    test_first();
    test_files();
    test_grey();
}

static void control_more(void)
{
    test_away();
    test_glide();
    test_turn();
    test_settings();
    test_long();
    test_many();
    test_slow();
    test_sizes();
    test_question();
}

static void part_apt(void) { airport_tab(shots); }
static void part_air(void) { scenario_tab(shots); }
static void part_lost(void) { nothing_lost(shots); }
static void part_xp(void) { xplane_page(shots); }
static void part_fms(void) { navigation_plans(shots); }
static void part_page(void) { navigation_page(shots); }
static void part_manual(void)
{
    manual_lesson(shots);
    if (shots != NULL)
        navigation_pictures(shots);
}
static void part_draw(void) { draw_routes(shots); }
static void part_frame(void) { control_frame(shots); }
static void part_wind(void) { the_wind(shots); }
static void part_clear(void) { the_clearance(shots); }
static void part_panel(void) { panel_of_one(shots); }

static void part_map(void) { the_map(shots); }
static void part_world(void) { many_airports(shots); }
static void part_places(void) { several_airports(shots); }
static void part_busy(void) { it_takes_a_while(shots); }
static void part_along(void) { routes_to_begin_on(shots); }

/* All that there is. None needs what another did: they can run side by side. */
static const struct {
    const char *name;
    void (*run)(void);
} part[] = {{"control", control_tab}, {"ways", control_ways}, {"more", control_more}, {"apt", part_apt}, {"air", part_air},
            {"lost", part_lost}, {"xp", part_xp}, {"nav", navigation_data}, {"fms", part_fms}, {"manual", part_manual},
            {"draw", part_draw}, {"any", anything}, {"frame", part_frame}, {"wind", part_wind}, {"clear", part_clear}, {"panel", part_panel},
            {"moment", at_the_wrong_moment}, {"map", part_map}, {"places", part_places}, {"press", presses},
            {"along", part_along}, {"world", part_world}, {"page", part_page}, {"busy", part_busy}};
#define PARTS (int)(sizeof part / sizeof part[0])

int main(int argc, char **argv)
{
    int i, rc;
    shots = argc > 1 ? argv[1] : NULL;
    if (getenv("SBXUI_LANG") != NULL) /* en-XA in a build with PSEUDO=1: which texts do not fit? */
        text_lang_set(text_lang_ok(text_lang_find(getenv("SBXUI_LANG"))));
    /* The file dialog starts in the user's folder: nothing of a test may go there. A run that was killed leaves its
     * folder, and process numbers come again. */
    i = 0;
    do {
        snprintf(home, sizeof home, "/tmp/sbxui-home-%ld-%d", (long)getpid(), i);
        rc = mkdir(home, 0700);
    } while (rc != 0 && errno == EEXIST && ++i < 1000);
    if (rc != 0 || setenv("HOME", home, 1) != 0) {
        printf("sbxui: no folder for the tests\n");
        return 1;
    }
    (void)atexit(home_gone);
    if (argc > 2) {
        airports(argc - 2, argv + 2);
        return bn_fails != 0;
    }
    if (getenv("SBXUI_ONLY") != NULL) { /* one of them, while it is worked on, or beside the others (sbxui.sh) */
        for (i = 0; i < PARTS && strcmp(getenv("SBXUI_ONLY"), part[i].name) != 0; i++) {}
        if (i == PARTS) {
            printf("sbxui: there is no part \"%s\"\n", getenv("SBXUI_ONLY"));
            return 1;
        }
        part[i].run();
    } else
        for (i = 0; i < PARTS; i++)
            part[i].run();
    printf("sbxui: %d checks, %d failures\n", bn_checks, bn_fails);
    return bn_fails != 0;
}
