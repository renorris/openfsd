/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A taxi route clicked and drawn on the map, at the airport of the manual (docs/examples/sweatbox/), where taxiways,
 * stands and holding points are close together: what is seen before a click, where the way ends, what the mouse is on when
 * the whole airport is in view, drawing with the button held, moving what was clicked, taking it back, and sending it.
 * And the window's title. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench.h"
#include "desk.h"
#include "gui/input.h"
#include "gui/sbxctl.h"
#include "gui/ui_sbxctl.h"
#include "sbxui.h"
#include "sweatbox/native.h"
#include "text/gui.h"
#include "text/sweatbox.h"

#define FILES "docs/examples/sweatbox/"

static const char *shots;
static sbx_apt apt;
static sbx_air air;

static void shot(const char *name)
{
    char z[600];
    CHECK(bn_cut_text() == 0);
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/draw-%s.png", shots, name);
    (void)bn_shot(z);
}

static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }
static const char *line(void) { return tab()->line; }

static void whole_file(const char *path, buf *b)
{
    char t[4096];
    size_t n;
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    buf_init(b, SBX_FILE_MAX);
    while (f != NULL && (n = fread(t, 1, sizeof t, f)) > 0)
        buf_put(b, t, n);
    if (f != NULL)
        fclose(f);
}

typedef struct { float x, y; } px;

static px on_screen(sbx_pt p)
{
    double x, y;
    px o;
    sbv_screen(sbc_view(tab()->c), sbc_xy(tab()->c, p), &x, &y);
    o.x = (float)x;
    o.y = (float)y;
    return o;
}

/* So far along a taxiway's longest piece. */
static sbx_pt along(const char *name, double part)
{
    size_t i, k;
    double most = 0.0;
    sbx_pt at = {0, 0};
    for (i = 0; i < apt.ns; i++)
        for (k = 1; apt.s[i].kind == SBX_TAXIWAY && strcmp(apt.s[i].name, name) == 0 && k < apt.s[i].npt; k++) {
            const sbx_pt a = apt.s[i].pt[k - 1u], b = apt.s[i].pt[k];
            if (sbx_dist_ft(a, b) > most) {
                most = sbx_dist_ft(a, b);
                at.lat = a.lat + (b.lat - a.lat) * part;
                at.lon = a.lon + (b.lon - a.lon) * part;
            }
        }
    CHECK(most > 0.0);
    return at;
}

static sbx_pt stand(const char *name)
{
    static const sbx_pt none;
    int i = sbx_apt_find(&apt, SBX_PARKING, name, NULL);
    CHECK(i >= 0);
    return i >= 0 ? apt.s[i].pt[0] : none;
}

static void hover(sbx_pt p)
{
    px at = on_screen(p);
    bn_move(at.x, at.y);
    bn_frames(2);
}

static void click(sbx_pt p)
{
    px at = on_screen(p);
    bn_click(at.x, at.y);
}

/* With the button held, through these places. */
static void draw(const sbx_pt *p, int n)
{
    px a = on_screen(p[0]);
    int i, k;
    bn_move(a.x, a.y);
    bn_press(0, 1);
    bn_frames(1);
    for (i = 1; i < n; i++) {
        px b = on_screen(p[i]);
        for (k = 1; k <= 12; k++) {
            bn_move(a.x + (b.x - a.x) * (float)k / 12.0f, a.y + (b.y - a.y) * (float)k / 12.0f);
            bn_frames(1);
        }
        a = b;
    }
}

static void let_go(void)
{
    bn_press(0, 0);
    bn_frames(2);
}

/* How far a way is from a place, at the most, for every one of its points: so close are two ways to each other. */
static double off(const sbx_pt *p, size_t n, const sbx_pt *q, size_t m)
{
    double worst = 0.0;
    size_t i, k;
    for (i = 0; i < n; i++) {
        double best = 1e30;
        for (k = 1; k < m; k++) {
            const double c = cos(q[k].lat * 3.14159265358979 / 180.0), bx = (q[k].lon - q[k - 1u].lon) * c, by = q[k].lat - q[k - 1u].lat,
                         px_ = (p[i].lon - q[k - 1u].lon) * c, py = p[i].lat - q[k - 1u].lat, d2 = bx * bx + by * by;
            double f = d2 > 0.0 ? (px_ * bx + py * by) / d2 : 0.0, d;
            f = f < 0.0 ? 0.0 : f > 1.0 ? 1.0 : f;
            d = hypot(px_ - f * bx, py - f * by) * 364567.0;
            best = d < best ? d : best;
        }
        worst = best > worst ? best : worst;
    }
    return worst;
}

static sbx_pt plan_end(void)
{
    static const sbx_pt none;
    CHECK(tab()->planned == 1 && tab()->plan.npt > 0);
    return tab()->planned == 1 && tab()->plan.npt > 0 ? tab()->plan.pt[tab()->plan.npt - 1u] : none;
}

/* Is the last word of the line a place, and not a name? */
static int ends_at_place(void)
{
    const char *w = strrchr(line(), ' ');
    sbx_pt at;
    return w != NULL && sbr_is_point(w + 1, strlen(w + 1), &at);
}

/* What is seen before a click is what comes of it: its end, its way, and the line. */
static void seen_then_clicked(const char *name, double part)
{
    static sbx_pt was[4096];
    sbx_pt p = along(name, part);
    char before[sizeof tab()->line];
    size_t n;
    snprintf(before, sizeof before, "%s", line());
    hover(p);
    bn_wait(0.3); /* the mouse rests */
    CHECK(tab()->seen_is == 2 && strcmp(line(), before) == 0);
    n = tab()->ahead.npt;
    CHECK(n > 1 && n <= sizeof was / sizeof was[0]);
    if (n < 2 || n > sizeof was / sizeof was[0])
        return;
    memcpy(was, tab()->ahead.pt, n * sizeof was[0]);
    CHECK(sbx_dist_ft(was[n - 1u], p) < 40.0); /* and nothing beyond the mouse */
    if (tab()->ahead.names[0])
        CHECK(bn_sees(bn_fill(T(gui_sweatbox_map_add_way), tab()->ahead.names, (int)(tab()->ahead.ft + 0.5))));
    click(p);
    CHECK(sbx_dist_ft(plan_end(), p) < 60.0);
    CHECK(tab()->planned == 1 && off(tab()->plan.pt, tab()->plan.npt, was, n) < 100.0);
    printf("drawn: %s, %.0f ft\n", line(), tab()->plan.length_ft);
}

static void begin(void)
{
    double end;
    bn_open(1360, 800, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(0);
    bn_frames(8);
    desk_lesson(&apt, &air, air.title, 4.0);
    end = bn_now + 10.0;
    while (!bn_sees("EIN123") && bn_now < end)
        bn_frames(1);
    CHECK(bn_click_on("EIN123"));
    bn_wait(0.5);
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_taxi))));
    sbc_fit_airport(tab()->c); /* the whole airport: the stands' rings are over the taxiways beside them */
    bn_frames(3);
    CHECK(strcmp(line(), "taxi ") == 0);
}

/* The three clicks that drew lines nobody had asked for, each on its own. */
static void clicks(void)
{
    char was[sizeof tab()->line];
    begin();
    shot("nothing");
    seen_then_clicked("F1", 0.5); /* it was the stand 404R */
    CHECK(strncmp(line(), "taxi f1 ", 8) == 0 && ends_at_place());
    shot("f1");
    bn_key(NK_KEY_TEXT_SELECT_ALL); /* all of it is chosen: all of it goes */
    bn_key(NK_KEY_BACKSPACE);
    CHECK(line()[0] == '\0');
    bn_type("taxi ");
    seen_then_clicked("F1", 0.5);
    bn_key(NK_KEY_BACKSPACE);
    CHECK(strcmp(line(), "taxi ") == 0 && tab()->route.n == 0);
    seen_then_clicked("F3", 0.5); /* it went on to the far end of F3 */
    CHECK(strstr(line(), " f3 ") != NULL && ends_at_place() && tab()->plan.length_ft < 3000.0);
    bn_key(NK_KEY_BACKSPACE);
    seen_then_clicked("M", 0.5); /* it went there and back again, 11354 ft */
    CHECK(strstr(line(), " m ") != NULL && tab()->plan.length_ft < 9000.0);
    shot("m");
    bn_key(NK_KEY_BACKSPACE);
    /* one after the other: the place goes when the way goes on, and comes back when that is taken back */
    seen_then_clicked("F1", 0.5);
    snprintf(was, sizeof was, "%s", line());
    seen_then_clicked("E1", 0.5);
    CHECK(strncmp(line(), "taxi f1 e1 ", 11) == 0 && ends_at_place() && tab()->route.n == 2);
    CHECK(bn_click_on("28L"));
    CHECK(strcmp(line(), "taxi f1 e1 28l") == 0 && tab()->route.n == 3);
    bn_key(NK_KEY_BACKSPACE);
    bn_key(NK_KEY_BACKSPACE);
    CHECK(strcmp(line(), was) == 0 && tab()->route.n == 1);
    /* the right button does the same where there is nothing to hold short of */
    {
        px at = on_screen(along("F1", 0.5));
        bn_move(at.x, at.y);
        bn_press(1, 1);
        bn_press(1, 0);
        bn_frames(0);
    }
    CHECK(strcmp(line(), "taxi ") == 0);
    /* a line that was written by hand loses a letter at a time */
    bn_type("f1");
    bn_key(NK_KEY_BACKSPACE);
    CHECK(strcmp(line(), "taxi f") == 0);
    bn_close();
}

/* What the mouse is on: a stand on its ring, the taxiway beside it. */
static void picking(void)
{
    begin();
    hover(stand("404R"));
    CHECK(strcmp(tab()->ahead.to, "404R") == 0);
    CHECK(tab()->ahead.names[0] ? bn_sees(bn_fill(T(gui_sweatbox_map_add_way_stand), tab()->ahead.names, "404R", (int)(tab()->ahead.ft + 0.5)))
                                : bn_sees(bn_fill(T(gui_sweatbox_map_add_way_only_stand), "404R", (int)(tab()->ahead.ft + 0.5))));
    click(stand("404R"));
    CHECK(strstr(line(), "@404r") != NULL && !ends_at_place());
    bn_key(NK_KEY_BACKSPACE);
    hover(along("F1", 0.5));
    CHECK(tab()->ahead.to[0] == '\0' && strstr(tab()->ahead.names, "F1") != NULL);
    bn_close();
}

/* With the button held. */
static void drawing(void)
{
    static const char *const VIA[] = {"F1", "E1"};
    const sbc *c;
    sbv_xy was;
    sbx_pt p[4], me;
    char before[sizeof tab()->line];
    float x, y;
    begin();
    c = tab()->c;
    me = tab()->pose[0].at;
    {
        size_t i;
        for (i = 0; i < (size_t)tab()->npose; i++)
            if (tab()->pose[i].id == tab()->sel)
                me = tab()->pose[i].at;
    }
    /* from the aircraft, along the taxiways that the mouse is over */
    p[0] = me;
    p[1] = along("LINK1", 0.5);
    p[2] = along(VIA[0], 0.5);
    p[3] = along(VIA[1], 0.5);
    was.x = sbc_view(c)->cx;
    was.y = sbc_view(c)->cy;
    draw(p, 4);
    CHECK(tab()->pen && strcmp(line(), "taxi ") == 0); /* it is drawn, and in the line when the button is let go */
    shot("pen");
    let_go();
    CHECK(!tab()->pen && strstr(line(), " f1 e1 ") != NULL && sbx_dist_ft(plan_end(), p[3]) < 60.0);
    CHECK(fabs(sbc_view(c)->cx - was.x) < 1.0 && fabs(sbc_view(c)->cy - was.y) < 1.0); /* the map stays */
    printf("drawn: %s, %.0f ft\n", line(), tab()->plan.length_ft);
    /* on from its end, and let go on the runway's number */
    {
        px a = on_screen(p[3]);
        bn_text t;
        int k;
        CHECK(bn_find("28L", 1, 0, &t));
        x = t.r.x + t.r.w / 2.0f;
        y = t.r.y + t.r.h / 2.0f;
        bn_move(a.x, a.y);
        bn_press(0, 1);
        bn_frames(1);
        for (k = 1; k <= 12; k++) {
            bn_move(a.x + (x - a.x) * (float)k / 12.0f, a.y + (y - a.y) * (float)k / 12.0f);
            bn_frames(1);
        }
        let_go();
    }
    CHECK(strstr(line(), " 28l") != NULL && !ends_at_place() && tab()->planned == 1);
    printf("drawn: %s\n", line());
    bn_key(NK_KEY_BACKSPACE);
    CHECK(strstr(line(), " 28l") == NULL && strstr(line(), " f1 e1 ") != NULL);
    /* where there is nothing the map is moved, and the way stays */
    snprintf(before, sizeof before, "%s", line());
    x = sbc_view(c)->x + 60.0f;
    y = sbc_view(c)->y + sbc_view(c)->h - 90.0f;
    bn_drag(x, y, x + 60.0f, y - 40.0f);
    bn_frames(2);
    CHECK(hypot(sbc_view(c)->cx - was.x, sbc_view(c)->cy - was.y) > 100.0 && strcmp(line(), before) == 0);
    bn_close();
}

/* A place that was clicked goes somewhere else, and what comes after it stays. */
static void moving(void)
{
    char was[sizeof tab()->line];
    sbx_pt p[2], end;
    begin();
    click(along("F3", 0.5));
    click(along("M", 0.5));
    CHECK(tab()->route.n == 2 && strstr(line(), "f2") == NULL);
    snprintf(was, sizeof was, "%s", line());
    end = plan_end();
    p[0] = along("F3", 0.5);
    p[1] = along("F2", 0.5);
    hover(p[0]);
    bn_wait(1.0);
    CHECK(bn_sees(T(gui_sweatbox_map_mark)));
    draw(p, 2);
    CHECK(strcmp(line(), was) == 0);
    shot("move");
    let_go();
    printf("drawn: %s\n", line());
    CHECK(tab()->route.n == 2 && strncmp(line(), "taxi f2 ", 8) == 0 && sbx_dist_ft(plan_end(), end) < 60.0);
    CHECK(off(&p[1], 1, tab()->plan.pt, tab()->plan.npt) < 30.0); /* it goes there */
    bn_key(NK_KEY_BACKSPACE);
    CHECK(tab()->route.n == 2 && strcmp(line(), was) == 0); /* that is taken back first */
    bn_close();
}

/* Sent by the second click of two. */
static void sending(void)
{
    char want[sizeof tab()->line + 16];
    int n;
    sbx_pt e = along("E1", 0.5);
    begin();
    click(along("F1", 0.5));
    bn_wait(1.0);
    n = desk_sent();
    click(e);
    snprintf(want, sizeof want, "EIN123: %s", line());
    CHECK(desk_sent() == n);
    click(e);
    CHECK(desk_sent() == n + 1 && strcmp(desk_last(), want) == 0 && line()[0] == '\0');
    printf("drawn: %s\n", desk_last());
    bn_close();
}

/* A push back is seen before it is clicked, too: where it goes, and not the whole taxiway. */
static int missing(sbx_pt to, double secs, int *how);

static sbx_pt beside(sbx_pt p, double deg, double ft) { return sbx_offset(p, sbx_norm360(deg), ft / 6076.12); }

static void drag(sbx_pt from, sbx_pt to)
{
    sbx_pt p[2];
    p[0] = from;
    p[1] = to;
    draw(p, 2);
    let_go();
}

static void end_of(const sbx_route *w, sbx_pt *at, double *nose)
{
    const sbx_pt *q = &w->pt[w->npt - 1u];
    *at = *q;
    *nose = w->back + 1u < w->npt ? sbx_bearing(q[-1], *q) : sbx_bearing(*q, q[-1]);
}

/* Pushed back over the taxiways: the places are clicked or drawn, tail first, and the nose is turned at the end. */
static void pushing(void)
{
    sbx_pt p, q, at;
    double nose, was;
    char said[sizeof tab()->line];
    uint32_t id;
    int i;
    begin();
    id = (uint32_t)(tab()->sel - 1000u);
    bn_chord(GK_ESC, 0);
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_push))));
    bn_frames(2);
    CHECK(strcmp(line(), "push ") == 0 && tab()->planned == 1); /* what `push` alone does */
    p = along("F1", 0.3);
    sbc_look(tab()->c, p, 0.62);
    bn_wait(1.0);
    end_of(&tab()->plan, &at, &was);
    shot("push-begin");
    p = beside(at, was + 180.0, 150.0); /* beside that, a click says where the nose points: as it always was */
    hover(p);
    CHECK(tab()->nose && tab()->seen_is == 2 && tab()->ahead.npt > 1);
    shot("push-nose");
    for (i = 0; i < 4; i++) { /* on no taxiway, but clearly on one side: that side */
        const double deg = i < 2 ? was + (i ? 40.0 : -40.0) : was + (i == 2 ? 140.0 : -140.0);
        ctl_write(tab(), "push ");
        bn_wait(0.5);
        q = beside(at, deg, 230.0);
        hover(q);
        CHECK(tab()->nose && !bn_sees(T(gui_sweatbox_map_push_no_taxiway)));
        click(q);
        CHECK(strncmp(line(), "push ", 5) == 0 && strlen(line()) > 5u && tab()->planned == 1);
        if (i < 2)
            CHECK(fabs(sbx_angle(tab()->plan.nose, was)) < 90.0);
        else
            CHECK(fabs(sbx_angle(tab()->plan.nose, was)) > 90.0);
    }
    ctl_write(tab(), "push ");
    bn_wait(0.5);
    q = beside(at, 150.0, 1900.0); /* on the grass it says why nothing can be there */
    hover(q);
    CHECK(bn_sees(T(gui_sweatbox_map_push_no_taxiway)));
    shot("push-nowhere");
    click(q);
    CHECK(strcmp(line(), "push ") == 0 && bn_sees(T(gui_sweatbox_map_push_no_taxiway)));
    click(p);
    CHECK(strncmp(line(), "push ", 5) == 0 && strstr(line(), "facing") == NULL && strchr(line(), '/') == NULL && tab()->planned == 1);
    end_of(&tab()->plan, &at, &nose);
    CHECK(fabs(sbx_angle(nose, was)) > 90.0 && bn_sees(tab()->plan.todo)); /* the taxiway bends there */
    {
        int hdg = (int)floor(sbx_norm360(tab()->plan.nose + apt.magvar) + 0.5);
        const char *w = strrchr(line(), ' ') + 1; /* the heading that it has there */
        CHECK(hdg == (w[0] - '0') * 100 + (w[1] - '0') * 10 + w[2] - '0');
    }
    bn_wait(1.0);
    p = along("E1", 0.5); /* farther on, over the taxiways */
    hover(p);
    bn_wait(0.3);
    CHECK(!tab()->nose && tab()->seen_is == 2);
    shot("push-ahead");
    click(p);
    CHECK(tab()->route.n == 1 && tab()->route.exact && tab()->planned == 1);
    end_of(&tab()->plan, &at, &was);
    CHECK(sbx_dist_ft(at, p) < 45.0 && tab()->plan.back + 1u == tab()->plan.npt);
    shot("push-way");
    snprintf(said, sizeof said, "%s", line());
    bn_wait(1.0);
    q = beside(at, was + 180.0, 400.0); /* the last drag: where the nose points */
    drag(at, q);
    CHECK(strncmp(line(), said, strlen(said)) == 0 && strstr(line(), " facing ") != NULL && tab()->planned == 1);
    end_of(&tab()->plan, &p, &nose);
    CHECK(sbx_dist_ft(at, p) < 5.0 && fabs(sbx_angle(nose, was)) > 150.0 && tab()->plan.back + 1u < tab()->plan.npt);
    hover(beside(at, was + 90.0, 900.0));
    shot("push-pull");
    bn_wait(1.0);
    bn_key(NK_KEY_BACKSPACE); /* taken back one after the other */
    CHECK(strcmp(line(), said) == 0);
    bn_key(NK_KEY_BACKSPACE);
    CHECK(strchr(line(), '/') == NULL && strlen(line()) > 5u);
    bn_key(NK_KEY_BACKSPACE);
    CHECK(strcmp(line(), "push ") == 0 && tab()->planned == 1);
    p = along("F1", 0.5);
    q = along("E1", 0.6);
    bn_wait(1.0);
    drag(p, q); /* drawn */
    CHECK(tab()->route.n == 1 && tab()->planned == 1 && tab()->route.exact);
    end_of(&tab()->plan, &at, &nose);
    CHECK(sbx_dist_ft(at, q) < 60.0);
    hover(beside(at, nose + 90.0, 900.0));
    shot("push-drawn");
    snprintf(said, sizeof said, "%s", line());
    {
        static sbx_pt drawn[600];
        size_t n = tab()->plan.npt < 600u ? tab()->plan.npt : 600u;
        sbx_way w;
        memcpy(drawn, tab()->plan.pt, n * sizeof drawn[0]);
        bn_key(NK_KEY_ENTER);
        for (i = 0; i < 40 && sbx_sim_way(desk_sim(), id, &w) != 1; i++)
            bn_wait(0.1);
        CHECK(sbx_sim_way(desk_sim(), id, &w) == 1 && w.push);
        CHECK(off(drawn, n, w.pt, w.npt) < 6.0 && off(w.pt, w.npt, drawn, n) < 6.0); /* what is sent is what was drawn */
        CHECK(sbx_dist_ft(drawn[n - 1u], w.pt[w.npt - 1u]) < 3.0);
        at = w.pt[w.npt - 1u];
    }
    bn_type("taxi 34"); /* and what comes behind it begins there, and stays */
    bn_wait(1.0);
    CHECK(tab()->planned == 1 && sbx_dist_ft(tab()->plan.pt[0], at) < 5.0);
    shot("push-taxi");
    q = tab()->plan.pt[tab()->plan.npt - 1u];
    bn_key(NK_KEY_ENTER);
    CHECK(missing(q, 3.0, &i) == 0 && i == 3);
    hover(beside(at, 45.0, 1500.0));
    shot("push-told");
    bn_close();
}

/* What changes nothing leaves nothing behind that has to be taken back. */
static void nothing_new(void)
{
    char was[sizeof tab()->line];
    sbx_pt p = along("F1", 0.5), me;
    int i;
    begin();
    me = ctl_pose_of(tab(), tab()->sel)->at;
    click(me); /* on the aircraft itself: its own stand is no place to go to */
    CHECK(strcmp(line(), "taxi ") == 0 && tab()->route.n == 0);
    click(p);
    snprintf(was, sizeof was, "%s", line());
    bn_wait(1.0);
    hover(me);
    CHECK(tab()->planned == 1 && !bn_sees("401R, "));
    click(me);
    CHECK(strcmp(line(), was) == 0 && tab()->route.n == 1);
    for (i = 0; i < 3; i++) { /* one place, again and again, but too slowly for a double click */
        bn_wait(1.0);
        click(p);
        CHECK(strcmp(line(), was) == 0 && tab()->route.n == 1);
    }
    bn_wait(1.0);
    bn_key(NK_KEY_BACKSPACE);
    CHECK(strcmp(line(), "taxi ") == 0 && tab()->route.n == 0);
    bn_close();
}

/* What is said of a route that was written, below what a click does: once, not over the line as well. */
static void said(void)
{
    begin();
    bn_type("a n6"); /* they do not meet: something to know */
    bn_move(1200, 600); /* not on the button, which has something to say too */
    bn_wait(0.5);
    CHECK(tab()->planned == 1 && tab()->plan.note[0] != '\0');
    CHECK(bn_says(tab()->plan.note) && bn_says(T(gui_sweatbox_map_banner_taxi_on)) && !bn_sees(".."));
    shot("note");
    bn_close();
}

static uint32_t it_id; /* the one that lands: others of the scenario come after it */
static const sbx_ac *it(void) { return sbx_sim_get(desk_sim(), it_id); }

static double from_runway(const sbx_pt *p, size_t n)
{
    int i = sbx_apt_find(&apt, SBX_RUNWAY, "28R", NULL);
    return off(p, n, apt.s[i].pt, apt.s[i].npt);
}

/* An aircraft that comes in to land on runway 28R. */
static void lands(const char *more)
{
    char z[64], cs[16];
    begin();
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_key(NK_KEY_BACKSPACE);
    bn_type("add i l j 28r 3 a320");
    bn_key(NK_KEY_ENTER);
    bn_type("un"); /* it runs */
    bn_key(NK_KEY_ENTER);
    bn_frames(6);
    it_id = sbx_sim_at(desk_sim(), sbx_sim_count(desk_sim()) - 1u)->id;
    snprintf(cs, sizeof cs, "%s", it()->callsign);
    CHECK(it()->st == SBX_ST_FINAL && bn_click_on(cs));
    bn_wait(0.5);
    if (more[0]) {
        snprintf(z, sizeof z, "%s", more);
        bn_type(z);
        bn_key(NK_KEY_ENTER);
        bn_wait(1.0);
    }
}

/* The route after the landing, up to its stand: what is seen before the click, what is sent, and what it does then. */
static void to_stand(const char *name, const char *picture)
{
    static sbx_pt was[4096];
    static sbx_way w;
    double end = bn_now + 400.0;
    sbx_pt p = stand(name);
    size_t n, i, k;
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_then_taxi))));
    sbc_fit_airport(tab()->c);
    bn_frames(3);
    CHECK(strcmp(line(), "taxi ") == 0);
    hover(p);
    bn_wait(0.3);
    CHECK(tab()->seen_is == 2 && strcmp(tab()->ahead.to, name) == 0);
    shot(picture);
    click(p);
    n = tab()->plan.npt;
    CHECK(tab()->planned == 1 && n > 1 && n <= sizeof was / sizeof was[0] && sbx_dist_ft(plan_end(), p) < 80.0);
    if (tab()->planned != 1 || n > sizeof was / sizeof was[0])
        return;
    memcpy(was, tab()->plan.pt, n * sizeof was[0]);
    printf("drawn: %s, %.0f ft\n", line(), tab()->plan.length_ft);
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    CHECK(strstr(it()->todo, "@200T") != NULL || strstr(it()->todo, "@200t") != NULL);
    while (bn_now < end && (!it()->on_ground || it()->st == SBX_ST_LANDING || it()->st == SBX_ST_CLEARING))
        bn_frames(6);
    CHECK(sbx_sim_way(desk_sim(), it_id, &w) == 1);
    CHECK(sbx_dist_ft(w.pt[w.npt - 1u], p) < 80.0);
    for (i = 0; i < w.npt && from_runway(&w.pt[i], 1) < 150.0; i++) {}
    CHECK(i < w.npt);
    for (k = i; k < w.npt; k++) /* off the runway, and never on it again; and along what was drawn */
        CHECK(from_runway(&w.pt[k], 1) > 150.0 && off(&w.pt[k], 1, was, n) < 100.0);
}

static void landing(void)
{
    double end;
    lands("");
    to_stand("200T", "final");
    bn_close();
    lands("exit n7"); /* a way off that it would not take by itself */
    CHECK(strcmp(it()->exit, "N7") == 0);
    to_stand("200T", "final-exit");
    CHECK(tab()->plan.npt == 0 || line()[0] == '\0');
    bn_close();
    lands("");
    end = bn_now + 200.0;
    while (bn_now < end && (it()->st == SBX_ST_FINAL || it()->gs_kt > 100.0))
        bn_frames(2);
    CHECK(it()->st == SBX_ST_LANDING);
    to_stand("200T", "roll");
    bn_close();
}

/* The title says what the window shows. */
static void titles(void)
{
    char z[200], want[200], what[160];
    begin();
    sct_session_title(what, sizeof what, desk_session[0].name, "EIDW");
    sct_title(want, sizeof want, what, 0, sbw_net_name(bn_w));
    sbw_title(bn_w, z, sizeof z);
    CHECK(strcmp(z, want) == 0 && strstr(z, desk_session[0].name) != NULL && strstr(z, "EIDW") != NULL);
    sbw_drop(bn_w, FILES "EIDW.airport.json");
    bn_wait(1.0);
    CHECK(sbw_tab_shown(bn_w) == SBW_AIRPORT);
    sct_title(want, sizeof want, "EIDW.airport.json", 0, sbw_net_name(bn_w));
    sbw_title(bn_w, z, sizeof z);
    CHECK(strcmp(z, want) == 0);
    sbw_go(bn_w, SBW_CONTROL);
    bn_frames(2);
    sct_title(want, sizeof want, what, 0, sbw_net_name(bn_w));
    sbw_title(bn_w, z, sizeof z);
    CHECK(strcmp(z, want) == 0);
    bn_close();
}

/* The way that it was told is on the map from the click on: as it was drawn until the server has it, then as the server says,
 * under way now and for later. */
static double shown_to(sbx_pt to, int *how)
{
    static sbx_pt p[V2_SBX_ROUTE_POINTS];
    ctl *t = tab();
    const v2_sbx_route *r = sbxc_route(sbw_box(bn_w), t->sel), *then = sbxc_route_then(sbw_box(bn_w), t->sel);
    double best = 1e9, d;
    size_t i;
    int k;
    *how = 0;
    for (k = 0; k < GONE_MAX; k++)
        if (t->gone[k].ac == t->sel && t->sel != 0 && (d = sbx_dist_ft(t->gone[k].way.pt[t->gone[k].way.npt - 1u], to)) < best) {
            best = d;
            *how = 1;
        }
    for (k = 0; k < 2; k++) {
        const v2_sbx_route *q = k ? then : r;
        const v2_sbx_point *pt = q == NULL ? NULL : k ? q->then : q->point;
        size_t n = q == NULL ? 0 : k ? q->nthen : q->npoint;
        for (i = 0; i < n; i++) {
            p[i].lat = pt[i].lat_e7 * 1e-7;
            p[i].lon = pt[i].lon_e7 * 1e-7;
        }
        if (n > 1u && (d = sbx_dist_ft(p[n - 1u], to)) < best) {
            best = d;
            *how = 2 + k;
        }
    }
    return best;
}

/* So many seconds, frame by frame: in how many the way there was missing. *how: what it was at last. */
static int missing(sbx_pt to, double secs, int *how)
{
    double end = bn_now + secs;
    int n = 0;
    while (bn_now < end) {
        bn_frames(1);
        n += shown_to(to, how) > 100.0;
    }
    return n;
}

static void typed(const char *z)
{
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_key(NK_KEY_BACKSPACE);
    bn_type(z);
    bn_key(NK_KEY_ENTER);
}

static void told(void)
{
    sbx_pt to = stand("106");
    int how, i;
    begin();
    typed("un");
    typed("push");
    bn_wait(3.0);
    CHECK(sbxc_route(sbw_box(bn_w), tab()->sel) != NULL && sbxc_route(sbw_box(bn_w), tab()->sel)->push);
    bn_type("taxi @106");
    bn_wait(1.0);
    CHECK(tab()->planned == 1);
    desk_hold = 1; /* the answer takes its time */
    bn_key(NK_KEY_ENTER);
    CHECK(missing(to, 0.6, &how) == 0 && how == 1);
    shot("told-sent");
    desk_hold = 0;
    CHECK(missing(to, 3.0, &how) == 0 && how == 3); /* behind the push */
    shot("told-push");
    typed("hold");
    CHECK(missing(to, 1.0, &how) == 0);
    typed("res");
    typed("p");
    CHECK(missing(to, 1.0, &how) == 0);
    { /* another one, and back */
        uint64_t it = tab()->sel;
        ctl_select(tab(), sbxc_by_callsign(sbw_box(bn_w), "BAW83K")->session, 1);
        bn_frames(3);
        ctl_select(tab(), it, 1);
        CHECK(missing(to, 0.5, &how) == 0 && how == 3);
    }
    typed("un");
    for (i = 0; i < 200 && how == 3; i++)
        CHECK(missing(to, 0.5, &how) == 0);
    CHECK(how == 2);
    CHECK(missing(to, 8.0, &how) == 0 && how == 2); /* it taxies along it */
    shot("told-taxi");

    typed("hold"); /* a new one in its place: to another end */
    bn_wait(1.0);
    to = stand("200C");
    bn_type("taxi @200c");
    bn_wait(0.5);
    CHECK(tab()->planned == 1);
    shot("told-new");
    desk_silent = 1;
    bn_key(NK_KEY_ENTER);
    CHECK(missing(to, 5.0, &how) == 0 && how == 1);
    bn_wait(12.0); /* nothing comes back: it is not there for ever */
    (void)shown_to(to, &how);
    CHECK(how != 1);
    desk_silent = 0;
    desk_refuse("taxi", "no"); /* and one that is refused was not told */
    bn_type("taxi @200c");
    bn_wait(0.5);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    (void)shown_to(to, &how);
    CHECK(how != 1);
    bn_close();

    begin(); /* a server that says nothing about later: what was sent stays, as something for later */
    desk_old = 1;
    to = stand("106");
    typed("un");
    typed("push");
    bn_wait(3.0);
    bn_type("taxi @106");
    bn_wait(1.0);
    bn_key(NK_KEY_ENTER);
    CHECK(missing(to, 4.0, &how) == 0 && how == 1);
    shot("told-older");
    for (i = 0; i < 200 && how == 1; i++)
        CHECK(missing(to, 0.5, &how) == 0);
    CHECK(how == 2);
    bn_close();
}

void draw_routes(const char *to)
{
    buf one, two;
    shots = to;
    whole_file(FILES "EIDW.airport.json", &one);
    whole_file(FILES "EIDW.scenario.json", &two);
    CHECK(sbx_airport_read(slice_make(one.p, one.len), &apt, NULL, NULL) == 0);
    CHECK(sbx_scenario_read(slice_make(two.p, two.len), &air, NULL, NULL) == 0);
    clicks();
    picking();
    drawing();
    moving();
    sending();
    told();
    pushing();
    nothing_new();
    said();
    landing();
    titles();
    sbx_apt_free(&apt);
    sbx_air_free(&air);
    buf_free(&one);
    buf_free(&two);
}
