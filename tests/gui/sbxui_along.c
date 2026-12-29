/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The form for new aircraft, its choice "On a route", at the invented airport XXDB (tests/unit/nav_world.h) with the real
 * simulation: a route is pasted, the map shows who would come and where, a click on it or the list moves the place, and what is
 * added is what was shown. SBXUI_ONLY=along runs this alone. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench.h"
#include "desk.h"
#include "gui/input.h"
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"
#include "sbxui.h"
#include "text/gui.h"
#include "text/sweatbox.h"
#include "../unit/nav_world.h"

#define IN "SOKRA UX14 LUMIX LUMI2R XXDB"
#define PAST "XXDK KUGAN X7 CAV XDB OSTIM XXFA"

static const char *shots;
static sbx_apt apt;

static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

/* asks: so many buttons on it end in dots, because more follows. */
static void shot_with(const char *name, int asks)
{
    char z[600];
    int cut = bn_cut_text(), crossed = bn_crossed(), dots = bn_dots();
    if (cut || crossed || dots)
        printf("%s: %d cut, %d crossed, %d shortened\n", name, cut, crossed, dots);
    CHECK(cut == 0 && crossed == 0 && dots <= asks);
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/along-%s.png", shots, name);
    (void)bn_shot(z);
}

static void shot(const char *name) { shot_with(name, 0); }

/* A window with a session at XXDB. data: it has navigation data; closed: which the window may not see. */
static void open_at(const sbx_apt *at, int w, int h, float scale, int data, int closed)
{
    char err[200] = "", file[600];
    v2_sbx_session *s;
    snprintf(file, sizeof file, "%s/along.conf", getenv("HOME"));
    bn_open(w, h, scale, file);
    desk_scene(0);
    desk_fly(1.0);
    s = &desk_session[0];
    if (at != NULL) {
        CHECK(sbx_sim_set_airport(desk_sim(), at, err, sizeof err) == 0);
        gw_copy(s->icao, sizeof s->icao, at->icao);
        gw_copy(s->airport, sizeof s->airport, at->icao);
        desk_airport(at);
    }
    gw_copy(s->name, sizeof s->name, "Lesson");
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    if (data) {
        const sbx_nav *n = nav_world();
        buf b;
        CHECK(n != NULL);
        buf_init(&b, SBX_NAV_FILE_MAX);
        CHECK(sbx_nav_write(n, &b) == 0);
        desk_shelve(V2_SBX_F_NAVDATA, "XXDB 2601", (const char *)b.p, b.len);
        CHECK(desk_navdata("XXDB 2601", closed) == 0);
        buf_free(&b);
        sbx_nav_drop(n);
    }
    bn_wait(1.0);
}

static void open(int w, int h, float scale, int data, int closed) { open_at(&apt, w, h, scale, data, closed); }

static void to_form(void)
{
    if (tab()->side != SIDE_ADD)
        bn_click_on(T(gui_sweatbox_control_add));
    if (tab()->add_how != ADD_ROUTE)
        bn_click_on(T(gui_sweatbox_add_on_route));
    bn_frames(2);
    CHECK(tab()->side == SIDE_ADD && tab()->add_how == ADD_ROUTE);
}

/* Pasted into the field, in place of what is in it. */
static void paste(const char *route)
{
    if (sbw_focused(bn_w) != EDIT_ADD_ROUTE)
        sbw_focus(bn_w, EDIT_ADD_ROUTE, 1);
    bn_frames(2);
    CHECK(sbw_focused(bn_w) == EDIT_ADD_ROUTE);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_clip_put(route);
    bn_key(NK_KEY_PASTE);
    bn_frames(3);
}

static bn_text button(const char *label)
{
    bn_text x;
    memset(&x, 0, sizeof x);
    CHECK(bn_find(label, 1, bn_count(label) - 1, &x));
    return x;
}

static void press(const char *label)
{
    bn_text x = button(label);
    bn_click(x.r.x + 4.0f, x.r.y + 4.0f);
}

static void hang(const char *label)
{
    bn_text x = button(label);
    bn_click(x.r.x + 140.0f, x.r.y + 8.0f);
    CHECK(tab()->adding.list != 0);
}

static void choose(const char *label, const char *what)
{
    hang(label);
    bn_click_on(what);
    CHECK(tab()->adding.list == 0);
}

/* The first time: the choice, a route pasted, "Add". */
static void first_time(void)
{
    const nav_along *a;
    char cs[12], z[64];
    int n;
    open(1360, 860, 1.0f, 1, 0);
    bn_click_on(T(gui_sweatbox_control_add));
    bn_click_on(T(gui_sweatbox_add_on_route));
    a = &tab()->nav->along;
    CHECK(sbw_focused(bn_w) == EDIT_ADD_ROUTE); /* it can be pasted at once */
    CHECK(bn_says(T(gui_sweatbox_add_route_text)) && !a->shows && bn_sees(T(gui_sweatbox_map_banner_no_route)));
    shot("empty");
    n = desk_sent();
    press(T(gui_sweatbox_add_add)); /* grey: it says what is missing */
    CHECK(desk_sent() == n && bn_says(T(gui_sweatbox_off_plan_route)));
    sbw_focus(bn_w, EDIT_ADD_ROUTE, 0);
    paste(IN);
    CHECK(a->shows && a->adds.n == 1);
    bn_wait(1.0);
    CHECK(bn_sees(bn_fill(T(gui_sweatbox_add_before), 10.0, "LUMIX")) && bn_sees(a->adds.ac[0].callsign) && bn_sees(a->adds.ac[0].type));
    CHECK(bn_sees(T(gui_sweatbox_map_banner_route)) && bn_sees("LUMIX") && bn_sees("SOKRA"));
    shot("arrival");
    gw_copy(cs, sizeof cs, a->adds.ac[0].callsign);
    press(T(gui_sweatbox_add_add));
    snprintf(z, sizeof z, "add as %s/", cs);
    CHECK(desk_sent() == n + 1 && strncmp(desk_last(), "add as ", 7) == 0 && strstr(desk_last(), " rte sokra ux14 lumix lumi2r xxdb") != NULL);
    bn_wait(0.5);
    CHECK(desk_nac == 1 && strcmp(desk_ac[0].callsign, cs) == 0); /* the same as was shown */
    CHECK(tab()->side == SIDE_AIRCRAFT && tab()->sel == desk_ac[0].session);
    CHECK(desk_ac[0].lnav == 1 && desk_ac[0].alt_ft > 20000 && desk_ac[0].alt_ft < 26000);
    bn_wait(1.0);
    shot_with("added", 2);
    bn_close();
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

static sbx_pt between(sbx_pt a, sbx_pt b, double k)
{
    a.lat += k * (b.lat - a.lat);
    a.lon += k * (b.lon - a.lon);
    return a;
}

static sbx_pt fix(const char *name)
{
    static const sbx_pt none;
    const sbx_along *w = &tab()->nav->along.adds.way;
    size_t i;
    for (i = 0; i < w->n && strcmp(w->p[i].name, name) != 0; i++) {}
    CHECK(i < w->n);
    return i < w->n ? w->p[i].pos : none;
}

/* Another place, another altitude, several of them, a route that was used before. */
static void changes(void)
{
    const nav_along *a;
    char names[3][12], z[80];
    px q;
    int n, i;
    open(1360, 860, 1.0f, 1, 0);
    to_form();
    a = &tab()->nav->along;
    paste("-N0450F330 SOKRA UX14\nLUMIX LUMI2R\n XXDB0045\r\n"); /* as it comes out of other programs */
    CHECK(a->shows && a->adds.note[0] == '\0');
    /* from the list: over a fix */
    hang(T(gui_sweatbox_add_where));
    CHECK(bn_sees(T(gui_sweatbox_add_suggested)) && bn_sees(bn_fill(T(gui_sweatbox_add_over), "SOKRA")) && bn_sees(bn_fill(T(gui_sweatbox_add_over), "DB501")));
    shot("places");
    bn_click_on(bn_fill(T(gui_sweatbox_add_over), "DB501"));
    CHECK(strcmp(tab()->add.place, "DB501") == 0 && a->shows && strstr(a->command, "add db501 as ") == a->command);
    CHECK(sbx_dist_nm(a->adds.ac[0].pos, fix("DB501")) < 0.3);
    gw_copy(names[0], sizeof names[0], a->adds.ac[0].callsign);
    /* typed */
    hang(T(gui_sweatbox_add_where));
    bn_type("lumix-25");
    bn_frames(2);
    CHECK(bn_sees(bn_fill(T(gui_sweatbox_add_before), 25.0, "LUMIX")));
    bn_key(NK_KEY_ENTER);
    CHECK(strcmp(tab()->add.place, "LUMIX-25") == 0 && fabs(sbx_dist_nm(a->adds.ac[0].pos, fix("LUMIX")) - 25.0) < 0.3);
    CHECK(strcmp(names[0], a->adds.ac[0].callsign) == 0); /* the same aircraft, somewhere else */
    hang(T(gui_sweatbox_add_where));
    bn_type("banor-5"); /* not on this route */
    bn_frames(2);
    CHECK(bn_sees(T(gui_sweatbox_add_nothing)));
    bn_chord(GK_ESC, 0);
    bn_frames(2);
    CHECK(tab()->adding.list == 0 && strcmp(tab()->add.place, "LUMIX-25") == 0);
    /* on the map: between two fixes, and on one */
    n = desk_sent();
    q = on_screen(between(fix("SOKRA"), fix("LUMIX"), 0.7));
    bn_move(q.x, q.y + 6.0f);
    bn_frames(2);
    CHECK(bn_sees_like(bn_fill(T(gui_sweatbox_add_before), 0.0, "LUMIX")) || bn_sees("LUMIX"));
    shot("click");
    bn_click(q.x, q.y + 6.0f);
    bn_frames(2);
    CHECK(strncmp(tab()->add.place, "LUMIX-", 6) == 0 && strcmp(tab()->add.place, "LUMIX-25") != 0 && desk_sent() == n && tab()->side == SIDE_ADD);
    CHECK(sbx_dist_nm(a->adds.ac[0].pos, between(fix("SOKRA"), fix("LUMIX"), 0.7)) < 2.0);
    q = on_screen(fix("LUMIX"));
    bn_click(q.x + 3.0f, q.y + 3.0f);
    bn_frames(2);
    CHECK(strcmp(tab()->add.place, "LUMIX") == 0);
    bn_click(q.x + 120.0f, q.y - 150.0f); /* beside it: nothing */
    CHECK(strcmp(tab()->add.place, "LUMIX") == 0 && desk_sent() == n);
    /* an altitude of its own */
    CHECK(bn_sees(T(gui_sweatbox_add_by_route)));
    q.x = button(T(gui_sweatbox_add_level)).r.x + 140.0f;
    q.y = button(T(gui_sweatbox_add_level)).r.y + 8.0f;
    bn_click(q.x, q.y);
    bn_type("nonsense");
    bn_frames(2);
    CHECK(tab()->add.alt < 0);
    n = desk_sent();
    press(T(gui_sweatbox_add_add));
    CHECK(desk_sent() == n && bn_says(T(gui_sweatbox_off_altitude)));
    bn_click(q.x, q.y);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("fl240");
    bn_frames(3);
    CHECK(tab()->add.alt == 24000 && a->shows && fabs(a->adds.ac[0].alt_ft - 24000.0) < 1.0 && bn_says(T(gui_sweatbox_add_keeps)));
    CHECK(!bn_says(T(gui_sweatbox_off_altitude)));
    shot("altitude");
    /* several */
    bn_click(q.x, q.y);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_key(NK_KEY_DEL);
    CHECK(tab()->adding.level[0] == '\0');
    choose(T(gui_sweatbox_add_count), "3");
    choose(T(gui_sweatbox_add_apart), bn_fill(T(gui_sweatbox_add_miles), "10"));
    bn_wait(0.3);
    CHECK(a->shows && a->adds.n == 3);
    for (i = 0; i < 3; i++) {
        gw_copy(names[i], sizeof names[i], a->adds.ac[i].callsign);
        CHECK(bn_sees(names[i]));
        CHECK(fabs(sbx_dist_nm(a->adds.ac[i].pos, fix("LUMIX")) - 10.0 * i) < 0.5);
    }
    shot("three");
    press(bn_fill(TN(gui_sweatbox_add_add_many, 3), 3));
    CHECK(strncmp(desk_last(), "arrivals lumix 3 10 as ", 23) == 0);
    bn_wait(0.5);
    CHECK(desk_nac == 3 && tab()->side == SIDE_AIRCRAFT);
    for (i = 0; i < 3; i++)
        CHECK(desk_find(names[i]) != NULL);
    /* the next one: the route is still there, the callsign is another one, and there is room behind the last of the three */
    to_form();
    CHECK(strstr(tab()->add.route, "SOKRA") != NULL && tab()->add.count == 1 && tab()->add.place[0] == '\0');
    choose(T(gui_sweatbox_add_where), bn_fill(T(gui_sweatbox_add_over), "LUMIX"));
    bn_wait(0.3);
    CHECK(a->shows && a->adds.note[0] != '\0' && strcmp(a->adds.ac[0].callsign, names[0]) != 0);
    for (i = 0; i < 3; i++)
        CHECK(sbx_dist_nm(a->adds.ac[0].pos, a->adds.way.p[0].pos) >= 0.0 && strcmp(a->adds.ac[0].callsign, names[i]) != 0);
    shot("behind");
    /* a type */
    choose(T(gui_sweatbox_add_kind), T(gui_sweatbox_add_regional));
    CHECK(!tab()->add.fits && a->shows && strstr(a->command, "add i l t lumix as ") == a->command);
    choose(T(gui_sweatbox_add_kind), T(gui_sweatbox_add_any_fits));
    CHECK(tab()->add.fits && a->shows);
    /* one that flies through, and then the first route again from the list */
    paste(PAST);
    bn_wait(1.0);
    CHECK(a->shows);
    q = on_screen(a->adds.ac[0].pos);
    CHECK(q.x > 300.0f && q.x < 1060.0f && q.y > 60.0f && q.y < 800.0f); /* the map went there */
    shot("overflight");
    press(T(gui_sweatbox_add_add));
    bn_wait(0.5);
    CHECK(desk_nac == 4);
    to_form();
    CHECK(a->shows && sbx_dist_nm(a->adds.ac[0].pos, sbx_sim_at(desk_sim(), 3)->pos) > 4.5); /* behind the one before, which still climbs */
    hang(T(gui_sweatbox_add_route));
    CHECK(bn_sees("XXDK - XXFA") && bn_count("SOKRA - XXDB") == 2);
    shot("used");
    bn_click_on("SOKRA - XXDB");
    CHECK(tab()->adding.list == 0 && strcmp(tab()->add.route, IN) == 0 && a->shows);
    /* Enter in the field adds it, too */
    n = desk_nac;
    sbw_focus(bn_w, EDIT_ADD_ROUTE, 0);
    bn_frames(2);
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(desk_nac == n + 1 && tab()->side == SIDE_AIRCRAFT);
    bn_wait(0.2);
    snprintf(z, sizeof z, "%s", sbw_conf(bn_w, "add.routes"));
    CHECK(strncmp(z, IN "|" PAST, strlen(IN "|" PAST)) == 0);
    bn_close();
}

/* What it cannot do, and says so. */
static void wrong(void)
{
    const nav_along *a;
    int n;
    open(1360, 860, 1.0f, 1, 0);
    to_form();
    a = &tab()->nav->along;
    paste("SOKRA QQQQQ LUMIX LUMI2R XXDB"); /* a name that nobody knows: which, and the rest is flown */
    CHECK(a->shows && strstr(a->adds.note, "QQQQQ") != NULL && bn_sees("QQQQQ"));
    bn_wait(1.5); /* the map goes there once nothing is typed */
    shot("unknown");
    paste("QQQQQ RRRRR");
    CHECK(!a->shows && a->is == 0 && strstr(a->adds.note, "QQQQQ") != NULL);
    bn_wait(0.5);
    shot("nothing");
    n = desk_sent();
    press(T(gui_sweatbox_add_add));
    CHECK(desk_sent() == n && bn_says(T(gui_sweatbox_off_add_wrong)));
    /* what the server refuses leaves the form as it is; and the next try has other callsigns */
    paste(IN);
    CHECK(a->shows);
    desk_refuse("add", "The session is full.");
    press(T(gui_sweatbox_add_add));
    bn_wait(0.3);
    CHECK(tab()->side == SIDE_ADD && desk_nac == 0 && strcmp(tab()->add.route, IN) == 0 && a->shows);
    bn_close();
    /* no data in the session: what to do about it, in the place of the form */
    open(1360, 860, 1.0f, 0, 0);
    to_form();
    CHECK(bn_says(bn_fill(T(gui_sweatbox_navdata_offer), "XXDB")) && bn_sees(bn_ask(T(gui_sweatbox_navdata_offer_page))) && !bn_sees(T(gui_sweatbox_add_route)));
    shot_with("no-data", 1);
    bn_click_on(T(gui_sweatbox_add_on_stand)); /* the others go on as they were */
    CHECK(tab()->add_how == ADD_STAND && bn_sees(T(gui_sweatbox_add_stand)));
    bn_close();
    /* nor without an airport */
    open_at(NULL, 1360, 860, 1.0f, 0, 0);
    to_form();
    CHECK(!bn_sees(T(gui_sweatbox_add_route)));
    shot_with("no-airport", 1);
    bn_close();
    /* data that this window may not see: it is added without a look at it before */
    open(1360, 860, 1.0f, 1, 1);
    to_form();
    paste(IN);
    a = &tab()->nav->along;
    CHECK(!a->shows && bn_says(T(gui_sweatbox_add_no_map)));
    shot("private");
    press(T(gui_sweatbox_add_add));
    bn_wait(0.5);
    CHECK(strcmp(desk_last(), "add rte sokra ux14 lumix lumi2r xxdb") == 0 && desk_nac == 1);
    bn_close();
}

static void sizes(void)
{
    static const struct {
        int w, h;
        float scale;
        const char *name;
    } S[] = {{1024, 700, 1.0f, "1024"}, {900, 640, 1.0f, "900"}, {1360, 860, 1.5f, "x15"}, {900, 640, 1.5f, "900x15"}};
    size_t i;
    char z[40];
    for (i = 0; i < sizeof S / sizeof S[0]; i++) {
        open(S[i].w, S[i].h, S[i].scale, 1, 0);
        to_form();
        paste(IN);
        choose(T(gui_sweatbox_add_count), "4");
        bn_wait(1.0);
        CHECK(tab()->nav->along.shows && bn_sees(tab()->nav->along.adds.ac[0].callsign));
        shot(S[i].name);
        hang(T(gui_sweatbox_add_where));
        snprintf(z, sizeof z, "%s-places", S[i].name);
        shot(z);
        bn_close();
    }
}

void routes_to_begin_on(const char *dir)
{
    shots = dir;
    CHECK(nav_world_apt(&apt) == 0);
    first_time();
    changes();
    wrong();
    sizes();
    sbx_apt_free(&apt);
}
