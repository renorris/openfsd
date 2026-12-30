/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A session with several airports, as the desk plays it to a window's client
 * (desk.h, client/sweatbox.h): what comes over the wire, and the map that shows
 * all of them. SBXUI_ONLY=places runs this alone. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "bench.h"
#include "client/sweatbox.h"
#include "desk.h"
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"
#include "gui/widgets.h"
#include "sbxui.h"
#include "sweatbox/native.h"
#include "../unit/nav_world.h"

/* The window's own client. A window shows it to others to look at only; here its part is played. */
static sbxc *box(void)
{
    union {
        const sbxc *look;
        sbxc *use;
    } u;
    u.look = sbw_box(bn_w);
    return u.use;
}
static const sbxc_view *view(void) { return sbxc_get(sbw_box(bn_w)); }
static long long clock_now(void) { return (long long)(bn_now * 1000.0); }

/* A window that is online. */
static void begin(void)
{
    bn_open(900, 600, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    bn_frames(4);
}

/* What it sends is answered: 1 done, 0 refused, -1 not yet. */
static int typed(const char *line, double wait_s)
{
    uint32_t id = sbxc_command(box(), desk_client(), 0, line, clock_now());
    const sbxc_line *l[SBXC_LINES];
    size_t n;
    CHECK(id != 0);
    bn_frames(3);
    if (wait_s > 0)
        bn_wait(wait_s);
    n = sbxc_lines(sbw_box(bn_w), 0, l, SBXC_LINES);
    while (n-- > 0)
        if (l[n]->cmd == id && (l[n]->kind == V2_SBX_R_OK || l[n]->kind == V2_SBX_R_ERROR))
            return l[n]->kind == V2_SBX_R_OK;
    return -1;
}

/* The layout of this one is here, whole, and its own. */
static int whole(const char *icao)
{
    const sbxc_airport *a = sbxc_airport_of(sbw_box(bn_w), icao);
    sbx_apt read;
    int ok;
    if (a == NULL || a->file == NULL || sbx_airport_read(slice_make(a->file, a->len), &read, NULL, NULL) != 0)
        return 0;
    ok = strcmp(read.icao, icao) == 0 && read.ns == desk_apt(1)->ns && a->r.state == V2_SBX_APT_HERE;
    sbx_apt_free(&read);
    return ok;
}

static void told_of_all(void)
{
    const sbxc_view *v;
    const v2_sbx_aircraft *a;
    int i, k;
    begin();
    desk_scene_at(4, 32);
    bn_frames(4);
    v = view();
    CHECK(v->server.max_airports == DESK_PLACES && v->nairports == 4 && v->nac == 32);
    CHECK(whole("EIZZ") && whole("EIZA") && whole("EIZB") && whole("EIZC"));
    CHECK(v->nairports == 4 && v->airports[0].r.primary && strcmp(v->airports[0].r.icao, "EIZZ") == 0 && v->airport == v->airports[0].file);
    CHECK(sbxc_current(box()) != NULL && strcmp(sbxc_current(box())->airports, "EIZZ EIZA EIZC") == 0);
    for (i = 0, k = 0; i < (int)v->nairports; i++) {
        CHECK(v->airports[i].r.aircraft == 8);
        k += v->airports[i].r.worked;
    }
    CHECK(k == 3);
    a = sbxc_by_callsign(box(), "RYR4CX"); /* the second one of the scene: it taxies at EIZA */
    CHECK(a != NULL && strcmp(a->at, "EIZA") == 0 && sbxc_airport_of(box(), a->at) != NULL);
    if (a != NULL) {
        const sbx_pt there = desk_at_no(1, 1200, 1700);
        CHECK(abs(a->lat_e7 - (int32_t)(there.lat * 1e7)) < 20 && abs(a->lon_e7 - (int32_t)(there.lon * 1e7)) < 20);
    }
    a = sbxc_by_callsign(box(), "EIN12A");
    CHECK(a != NULL && strcmp(a->at, "EIZZ") == 0 && sbxc_airport_of(box(), a->at) == &v->airports[0]); /* which the server left empty */

    desk_drop("EIZB");
    bn_frames(4);
    CHECK(view()->nairports == 3 && sbxc_airport_of(box(), "EIZB") == NULL);
    /* out of the session, and in again */
    CHECK(typed("leave", 0) == 1 && view()->nairports == 0);
    CHECK(typed("join 1", 0) == 1 && view()->nairports == 3 && whole("EIZZ") && whole("EIZC"));
    bn_close();
}

static void by_command(void)
{
    const v2_sbx_found *f;
    const char *of;
    begin();
    desk_scene(6);
    bn_frames(4);
    CHECK(view()->nairports == 1 && sbxc_current(box())->airports[0] == '\0');
    CHECK(typed("airport eiza", 0) == 1 && whole("EIZA") && sbxc_airport_of(box(), "EIZA")->r.worked);
    CHECK(typed("center EIZB", 0) == 1 && whole("EIZB") && !sbxc_airport_of(box(), "EIZB")->r.worked);
    CHECK(strcmp(sbxc_current(box())->icao, "EIZZ") == 0 && strcmp(sbxc_current(box())->airports, "EIZZ EIZA") == 0);
    CHECK(typed("airport EIZA off", 0) == 1 && !sbxc_airport_of(box(), "EIZA")->r.worked && typed("airport EIZZ off", 0) == 0);
    CHECK(typed("airports", 0) == 1 && strncmp(desk_last(), "airports", 8) == 0);
    CHECK(typed("airport XXDC", 0) == 0 && view()->nairports == 3); /* nobody has it */

    /* its airport data comes, and this one is in it */
    desk_source.state = V2_SBX_SOURCE_COMING;
    desk_source.percent = 60;
    desk_tell();
    bn_frames(4);
    CHECK(view()->source.state == V2_SBX_SOURCE_COMING && view()->source.percent == 60);
    sbxc_find(box(), 1, "merrow");
    bn_wait(0.5);
    f = sbxc_found(box(), 1, &of);
    CHECK(f != NULL && f->coming && f->nhit == 0 && strcmp(of, "merrow") == 0);
    desk_source.state = V2_SBX_SOURCE_READY;
    desk_tell();
    bn_wait(0.5);
    CHECK(typed("airport ZZMA", 0) == -1 && sbxc_airport_of(box(), "ZZMA") != NULL && sbxc_airport_of(box(), "ZZMA")->r.state == V2_SBX_APT_COMING);
    bn_wait(1.0);
    CHECK(sbxc_airport_of(box(), "ZZMA")->file != NULL && sbxc_airport_of(box(), "ZZMA")->r.source == V2_SBX_FROM_SERVER);
    CHECK(strcmp(sbxc_airport_of(box(), "ZZMA")->r.name, "Merrow Field") == 0);
    bn_close();
}

/* A server that knows no more than one: the window says that it can show several, and hears of the first one alone. */
static void of_the_first(void)
{
    bn_open(900, 600, 1.0f, "");
    desk_one = 1;
    bn_net(SBW_ONLINE, NULL);
    bn_frames(4);
    desk_scene_at(3, 6);
    bn_frames(4);
    CHECK(view()->server.max_airports == 0 && view()->nairports == 1 && view()->nac == 6 && whole("EIZZ"));
    CHECK(view()->airport == view()->airports[0].file && sbxc_airport_of(box(), "")->r.primary);
    bn_close();
}

/* ---- on the map ---------------------------------------------------------------------------- */

static const char *shots;
static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

static void shot(const char *name)
{
    char path[600];
    if (shots == NULL)
        return;
    snprintf(path, sizeof path, "%s/%s.png", shots, name);
    CHECK(bn_shot(path) == 0);
}

/* The mouse rests on the airport's button: who made the airport is said, when its file says it. */
static void who_made_it(void)
{
    sbx_apt a;
    char all[400], first[60];
    begin();
    desk_scene(2);
    bn_wait(1.0);
    bn_move(tab()->airport_at.x + 20.0f, tab()->airport_at.y + 8.0f);
    bn_wait(1.0);
    CHECK(bn_find("X-Plane Scenery Gateway", 0, 0, NULL) == 0);
    CHECK(sbx_apt_copy(&a, desk_apt_no(0)) == 0);
    gw_copy(a.credits.source, sizeof a.credits.source, "X-Plane Scenery Gateway");
    gw_copy(a.credits.license, sizeof a.credits.license, "GPL 2.0");
    gw_copy(a.credits.authors, sizeof a.credits.authors, "Hollybrook, Sedgewick");
    desk_airport(&a);
    desk_tell();
    bn_move(400.0f, 400.0f);
    bn_wait(1.0);
    bn_move(tab()->airport_at.x + 20.0f, tab()->airport_at.y + 8.0f);
    bn_wait(1.0);
    sbx_credits_text(&a.credits, text_lang_now, all, sizeof all);
    snprintf(first, sizeof first, "%.30s", all);
    CHECK(bn_find(first, 0, 0, NULL) == 1 && bn_find("Hollybrook", 0, 0, NULL) == 1);
    shot("places-credits");
    sbx_apt_free(&a);
    bn_close();
}

static void many(int w, int h, int places, int n)
{
    bn_open(w, h, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    bn_frames(4);
    desk_scene_at(places, n);
    bn_wait(1.0);
}

/* This airport in another place, true to scale there. */
static void placed(sbx_apt *a, const sbx_apt *of, const char *icao, sbx_pt was, sbx_pt to)
{
    sbv_plane from, at;
    size_t i, k;
    CHECK(sbx_apt_copy(a, of) == 0);
    gw_copy(a->icao, sizeof a->icao, icao);
    sbv_plane_at(&from, was);
    sbv_plane_at(&at, to);
    for (i = 0; i < a->ns; i++)
        for (k = 0; k < a->s[i].npt; k++)
            a->s[i].pt[k] = sbv_from(&at, sbv_to(&from, a->s[i].pt[k]));
    for (i = 0; i < a->nring; i++)
        for (k = 0; k < a->ring[i].npt; k++)
            a->ring[i].pt[k] = sbv_from(&at, sbv_to(&from, a->ring[i].pt[k]));
}

static sbx_pt beside(double east_nm, double north_nm) { return desk_at_no(0, east_nm * SBV_FT_PER_NM, north_nm * SBV_FT_PER_NM); }

/* A neighbour of the first one. */
static void neighbour(const char *icao, double east_nm, double north_nm, int worked)
{
    sbx_apt a;
    placed(&a, desk_apt_no(0), icao, beside(0, 0), beside(east_nm, north_nm));
    (void)desk_add(icao, &a, worked);
    sbx_apt_free(&a);
}

/* ---- the canvas alone ---- */

/* Of these made-up airports and their neighbours. */
static sbc *with(int n)
{
    sbc *c = sbc_new();
    int i;
    for (i = 0; i < n; i++)
        CHECK(sbc_airport_put(c, desk_apt_no(i)->icao, desk_apt_no(i), 7u + (unsigned)i) == 0);
    return c;
}

static double x_of(const sbc *c, sbx_pt p)
{
    double x, y;
    sbv_screen(sbc_view(c), sbc_xy(c, p), &x, &y);
    return x;
}

static double y_of(const sbc *c, sbx_pt p)
{
    double x, y;
    sbv_screen(sbc_view(c), sbc_xy(c, p), &x, &y);
    return y;
}

static double off_by(const sbc *c, sbx_pt p, double x, double y) { return hypot(x_of(c, p) - x, y_of(c, p) - y); }

/* Fitted into the window, each of many looks as it does alone in a session: the same picture to the last triangle. */
static void as_if_alone(void)
{
    static const int no[] = {0, 1, 5, 15};
    sbc *all = with(16);
    size_t i;
    bn_open(1280, 800, 1.0f, "");
    bn_canvas(all);
    for (i = 0; i < sizeof no / sizeof no[0]; i++) {
        const sbx_apt *a = desk_apt_no(no[i]);
        sbc *one = sbc_new();
        uint64_t h;
        CHECK(sbc_airport(one, a) == 0);
            bn_canvas(one);
        bn_canvas(one);
        h = bn_hash();
        sbc_about(all, a->icao);
        sbc_fit_airport(all);
        sbc_about(all, "");
        bn_canvas(all);
        bn_canvas(all);
        CHECK(bn_hash() == h && strcmp(sbc_at(all), a->icao) == 0);
        /* and so does an airport that was put as the only one */
        sbc_free(one);
        one = sbc_new();
        CHECK(sbc_airport_put(one, a->icao, a, 1) == 0 && sbc_airports(one) == 1);
        bn_canvas(one);
        bn_canvas(one);
        CHECK(bn_hash() == h);
        /* or that is the only one again */
        CHECK(sbc_airport_put(one, desk_apt_no(3)->icao, desk_apt_no(3), 1) == 0);
        bn_canvas(one);
        sbc_airport_drop(one, desk_apt_no(3)->icao);
        sbc_fit_airport(one);
        bn_canvas(one);
        bn_canvas(one);
        CHECK(bn_hash() == h && sbc_airports(one) == 1);
        sbc_free(one);
    }
    bn_close();
    sbc_free(all);
}

/* What is in the window goes as far as the mouse, wherever the map's plane goes meanwhile; and what is under the mouse stays under it. */
static void no_jump(void)
{
    sbc *c = with(16);
    sbx_pt under, corner[4];
    double most = 0.0, turned = 0.0;
    int i, k, planes = 0;
    bn_open(1280, 800, 1.0f, "");
    bn_canvas(c);
    sbc_look(c, desk_at_no(0, 0, 0), 30.0);
    bn_canvas(c);
    for (i = 0; i < 40; i++) { /* so often across most of the window: 1000 miles east, then north */
        const float dx = i < 25 ? -20.0f : 0.0f, dy = i < 25 ? 0.0f : 12.0f;
        float x = i < 25 ? 1150.0f : 600.0f, y = i < 25 ? 400.0f : 100.0f;
        bn_move(x, y);
        bn_canvas(c);
        bn_press(0, 1);
        bn_canvas(c);
        under = sbc_pt(c, sbv_world(sbc_view(c), (double)x, (double)y));
        for (k = 0; k < 50; k++) {
            const uint32_t plane = sbc_plane(c);
            int j;
            double was[4][2];
            for (j = 0; j < 4; j++) {
                corner[j] = sbc_pt(c, sbv_world(sbc_view(c), j & 1 ? 1270.0 : 10.0, j & 2 ? 790.0 : 10.0));
                was[j][0] = x_of(c, corner[j]) + (double)dx;
                was[j][1] = y_of(c, corner[j]) + (double)dy;
            }
            x += dx;
            y += dy;
            bn_move(x, y);
            bn_canvas(c);
            planes += sbc_plane(c) != plane;
            for (j = 0; j < 4; j++)
                most = fmax(most, off_by(c, corner[j], was[j][0], was[j][1]));
            CHECK(off_by(c, under, (double)x, (double)y) < 0.05);
        }
        bn_press(0, 0);
        bn_canvas(c);
        {
            sbv_xy mid;
            double d;
            mid.x = sbc_view(c)->cx;
            mid.y = sbc_view(c)->cy;
            d = sbc_dir(c, sbc_pt(c, mid), 0.0);
            turned = fmax(turned, d > 180.0 ? 360.0 - d : d);
        }
    }
    printf("the plane moved in %d of 2000 frames: %.2f units beside the mouse at the most, north within %.2f degrees\n", planes, most, turned);
    CHECK(planes > 100 && most < 1.5 && turned < 1.0);
    /* and with the wheel, out to the whole map and in at another place */
    for (i = 0; i < 120; i++) {
        const float x = i < 60 ? 300.0f : 900.0f, y = i < 60 ? 200.0f : 600.0f;
        bn_move(x, y);
        bn_canvas(c);
        under = sbc_pt(c, sbv_world(sbc_view(c), (double)x, (double)y));
        bn_wheel(i < 60 ? -1.0f : 1.0f);
        bn_canvas(c);
        CHECK(off_by(c, under, (double)x, (double)y) < 0.05);
    }
    bn_close();
    sbc_free(c);
}

/* Which airport the map is at (sbc_at): never another one while the first is seen, nor while a button is down. */
static void at_which(void)
{
    sbc *c = with(3);
    int k;
    float x = 1200.0f;
    bn_open(1280, 800, 1.0f, "");
    bn_canvas(c);
    CHECK(strcmp(sbc_at(c), "EIZZ") == 0 && sbc_airport_gen(c, "EIZA") == 8 && sbc_airport_gen(c, "EIXX") == 0);
    sbc_look(c, desk_at_no(1, 0, 0), 120.0); /* the first is seen too */
    bn_canvas(c);
    CHECK(strcmp(sbc_at(c), "EIZZ") == 0);
    sbc_look(c, desk_at_no(1, 0, 0), 5.0);
    bn_canvas(c);
    CHECK(strcmp(sbc_at(c), "EIZA") == 0);
    sbc_look(c, desk_at_no(1, 60.0 * SBV_FT_PER_NM, 0), 5.0); /* nothing is there: still that one */
    bn_canvas(c);
    CHECK(strcmp(sbc_at(c), "EIZA") == 0);
    sbc_look(c, desk_at_no(0, 9.0 * SBV_FT_PER_NM, 0), 3.0); /* on an approach to another one, and that is not in view either */
    bn_canvas(c);
    CHECK(strcmp(sbc_at(c), "EIZZ") == 0);
    sbc_look(c, desk_at_no(0, 60.0 * SBV_FT_PER_NM, 0), 3.0);
    bn_canvas(c);
    CHECK(strcmp(sbc_at(c), "EIZZ") == 0);
    sbc_look(c, desk_at_no(1, 0, 0), 5.0);
    bn_canvas(c);
    CHECK(strcmp(sbc_at(c), "EIZA") == 0);
    /* dragged over to it: only when the button is let go */
    sbc_look(c, desk_at_no(2, -40.0 * SBV_FT_PER_NM, 0), 20.0);
    bn_canvas(c);
    CHECK(strcmp(sbc_at(c), "EIZA") == 0);
    bn_move(1200.0f, 400.0f);
    bn_canvas(c);
    bn_press(0, 1);
    bn_canvas(c);
    for (k = 1; k <= 60; k++) {
        x = 1200.0f - (float)k * (float)(40.0 * SBV_FT_PER_NM * sbc_view(c)->ppf) / 60.0f;
        bn_move(x, 400.0f);
        bn_canvas(c);
    }
    CHECK(strcmp(sbc_at(c), "EIZA") == 0);
    bn_press(0, 0);
    bn_canvas(c);
    bn_canvas(c);
    CHECK(strcmp(sbc_at(c), "EIZB") == 0);
    /* it leaves: another one that is there, and at the end none */
    sbc_airport_drop(c, "EIZB");
    bn_canvas(c);
    CHECK(strcmp(sbc_at(c), "EIZZ") == 0);
    sbc_airport_drop(c, "EIZZ");
    sbc_airport_drop(c, "EIZA");
    bn_canvas(c);
    CHECK(sbc_at(c)[0] == '\0' && sbc_airports(c) == 0);
    bn_close();
    sbc_free(c);
}

/* A small one where nothing happens is on no wide map; one with aircraft is, and so is the one that the map is at. */
static void small(void)
{
    static const double across[] = {500.0, 170.0, 130.0, 60.0};
    sbc *c = with(1);
    sbx_apt a;
    size_t i;
    placed(&a, desk_apt_no(0), "EIYS", beside(0, 0), beside(15.0, 0));
    for (i = 0; i < a.ns; i++)
        if (a.s[i].kind == SBX_RUNWAY) { /* 4500 ft at the most are left */
            sbx_pt *p = a.s[i].pt;
            const size_t last = a.s[i].npt - 1u;
            const double f = fmin(1.0, 4500.0 / sbx_dist_ft(p[0], p[last]));
            p[1].lat = p[0].lat + (p[last].lat - p[0].lat) * f;
            p[1].lon = p[0].lon + (p[last].lon - p[0].lon) * f;
            a.s[i].npt = 2;
        }
    CHECK(sbc_airport_put(c, "EIYS", &a, 1) == 0);
    bn_open(1280, 800, 1.0f, "");
    bn_canvas(c);
    for (i = 0; i < 4u; i++) {
        sbc_ring(c, "EIYS", beside(15.0, 0), NULL, 0, 0);
        sbc_look(c, beside(7.0, 0), across[i] * 800.0 / 1280.0);
        bn_canvas(c);
        CHECK(strcmp(sbc_at(c), "EIZZ") == 0 && bn_count("EIZZ") == 1);
        CHECK(bn_count("EIYS") == (across[i] < 150.0));
        sbc_ring(c, "EIYS", beside(15.0, 0), "1 aircraft", 0, 0);
        bn_canvas(c);
        CHECK(bn_count("EIYS") == 1);
    }
    sbc_ring(c, "EIYS", beside(15.0, 0), NULL, 0, 0);
    sbc_look(c, beside(15.0, 0), 3.0); /* the map goes there */
    bn_canvas(c);
    CHECK(strcmp(sbc_at(c), "EIYS") == 0);
    sbc_look(c, beside(15.0, 0), 300.0);
    bn_canvas(c);
    CHECK(strcmp(sbc_at(c), "EIYS") == 0 && bn_count("EIYS") == 1);
    bn_close();
    sbx_apt_free(&a);
    sbc_free(c);
}

/* A click knows whose surface it is; from far away there is only the ring. */
static void whose(void)
{
    sbc *c = with(4);
    sbc_hit h;
    int i;
    size_t s;
    bn_open(1280, 800, 1.0f, "");
    bn_canvas(c);
    for (i = 3; i >= 0; i--) {
        const sbx_apt *a = desk_apt_no(i);
        int stands = 0;
        sbc_about(c, a->icao);
        sbc_fit_airport(c);
        sbc_about(c, "");
        bn_canvas(c);
        for (s = 0; s < a->ns; s++) {
            float x, y;
            if (a->s[s].kind != SBX_PARKING)
                continue;
            x = (float)x_of(c, a->s[s].pt[0]);
            y = (float)y_of(c, a->s[s].pt[0]);
            CHECK(sbc_pick(c, x, y, 5.0, SBC_ON_STAND, &h) && strcmp(h.icao, a->icao) == 0 && h.surface == (int)s);
            CHECK(sbc_pick_of(c, a->icao, x, y, 5.0, SBC_ON_STAND, &h) && h.surface == (int)s);
            CHECK(!sbc_pick_of(c, desk_apt_no((i + 1) % 4)->icao, x, y, 5.0, SBC_ON_ANY, &h));
            stands++;
        }
        CHECK(stands > 10 && sbc_ring_at(c, 640.0f, 400.0f) == NULL && !sbc_is_ring(c, a->icao));
    }
    sbc_look(c, desk_at_no(0, 0, 0), 150.0);
    bn_canvas(c);
    for (i = 0; i < 4; i++) {
        const sbx_pt p = desk_at_no(i, 0, 0);
        const float x = (float)x_of(c, p), y = (float)y_of(c, p);
        CHECK(sbc_is_ring(c, desk_apt_no(i)->icao) && sbc_ring_at(c, x, y) != NULL && strcmp(sbc_ring_at(c, x, y), desk_apt_no(i)->icao) == 0);
        CHECK(!sbc_pick(c, x, y, 20.0, SBC_ON_ANY, &h));
    }
    /* one that is known, without a layout: a ring at its place; and the layout comes, and nothing jumps */
    {
        const sbx_pt p = desk_at_no(5, 0, 0);
        sbc_ring(c, "EIZE", p, "", 0, 1);
        sbc_look(c, p, 4.0);
        bn_canvas(c);
        CHECK(sbc_airports(c) == 5 && sbc_is_ring(c, "EIZE") && fabs(x_of(c, p) - 640.0) < 0.1 && bn_count("EIZE") == 1);
        CHECK(sbc_airport_put(c, "EIZE", desk_apt_no(5), 3) == 0);
        bn_canvas(c);
        CHECK(!sbc_is_ring(c, "EIZE") && fabs(x_of(c, p) - 640.0) < 0.1 && sbc_airport_gen(c, "EIZE") == 3 && bn_count("28R") == 1);
        CHECK(sbc_pick(c, 640.0f, 400.0f, 400.0, SBC_ON_ANY, &h) && strcmp(h.icao, "EIZE") == 0);
        CHECK(sbc_ways(c, "EIZE", 0) == NULL && sbc_ways(c, "EIZE", 1) != NULL && sbc_ways(c, "EIZE", 0) != NULL && sbc_ways(c, "EIZZ", 0) == NULL);
    }
    bn_close();
    sbc_free(c);
}

/* ---- the tab Control ---- */

static void click(sbx_pt p) { bn_click((float)x_of(tab()->c, p), (float)y_of(tab()->c, p)); }

/* Half way along a taxiway's longest piece there. */
static sbx_pt along(const sbx_apt *a, const char *name)
{
    size_t i, k;
    double most = 0.0;
    sbx_pt at = {0, 0};
    for (i = 0; i < a->ns; i++)
        for (k = 1; a->s[i].kind == SBX_TAXIWAY && strcmp(a->s[i].name, name) == 0 && k < a->s[i].npt; k++)
            if (sbx_dist_ft(a->s[i].pt[k - 1u], a->s[i].pt[k]) > most) {
                most = sbx_dist_ft(a->s[i].pt[k - 1u], a->s[i].pt[k]);
                at.lat = (a->s[i].pt[k - 1u].lat + a->s[i].pt[k].lat) / 2.0;
                at.lon = (a->s[i].pt[k - 1u].lon + a->s[i].pt[k].lon) / 2.0;
            }
    CHECK(most > 0.0);
    return at;
}

static void pick(const char *cs)
{
    const v2_sbx_aircraft *a = sbxc_by_callsign(box(), cs);
    CHECK(a != NULL);
    if (a != NULL)
        ctl_pick(tab(), a->session);
    bn_wait(1.0);
}

static void look(int place, double nm)
{
    sbc_look(tab()->c, desk_at_no(place, 0, 0), nm);
    bn_wait(0.5);
}

/* Taxi, push back, stands, crossing: at the airport of the aircraft, which is not the session's first one. */
static void at_two(void)
{
    const sbx_apt *a = desk_apt_no(1), *b = desk_apt_no(2);
    size_t n;
    many(1360, 860, 3, 16);
    CHECK(sbc_airports(tab()->c) == 3 && strcmp(sbc_at(tab()->c), "EIZZ") == 0 && bn_count("EIZZ") >= 1);

    pick("RYR4CX"); /* it taxies at EIZA */
    CHECK(strcmp(sbc_at(tab()->c), "EIZA") == 0);
    look(1, 2.5);
    ctl_write(tab(), "taxi ");
    bn_frames(3);
    click(along(a, "G"));
    CHECK(tab()->planned == 1 && tab()->plan.npt > 1 && strncmp(tab()->line, "taxi ", 5) == 0 && strlen(tab()->line) > 6);
    CHECK(tab()->planned == 1 && sbx_dist_ft(tab()->plan.pt[tab()->plan.npt - 1u], along(a, "G")) < 60.0);
    printf("at EIZA: %s, %.0f ft\n", tab()->line, tab()->plan.length_ft);
    shot("places-taxi");
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(strncmp(desk_last(), "RYR4CX: taxi ", 13) == 0);

    /* and drawn with the button down, from the aircraft over its taxiways */
    {
        const sbx_pt to = along(a, "L");
        const char *w;
        int i;
        sbx_pt from = desk_at_no(1, 1200, 1700);
        ctl_write(tab(), "taxi ");
        bn_wait(0.5);
        bn_move((float)x_of(tab()->c, from), (float)y_of(tab()->c, from));
        bn_press(0, 1);
        bn_frames(1);
        for (i = 1; i <= 24; i++) {
            const sbx_pt by = i <= 12 ? along(a, "G") : to, was = i <= 12 ? from : along(a, "G");
            const double part = (double)((i - 1) % 12 + 1) / 12.0;
            sbx_pt p;
            p.lat = was.lat + (by.lat - was.lat) * part;
            p.lon = was.lon + (by.lon - was.lon) * part;
            bn_move((float)x_of(tab()->c, p), (float)y_of(tab()->c, p));
            bn_frames(1);
        }
        CHECK(tab()->pen == 1);
        bn_press(0, 0);
        bn_frames(3);
        w = strstr(tab()->line, " l");
        CHECK(tab()->planned == 1 && w != NULL && sbx_dist_ft(tab()->plan.pt[tab()->plan.npt - 1u], to) < 150.0);
        printf("drawn at EIZA: %s, %.0f ft\n", tab()->line, tab()->plan.length_ft);
        ctl_write(tab(), "");
    }
    /* from far away the airport is a ring, and still the one selected is there */
    look(1, 150.0);
    CHECK(sbc_is_ring(tab()->c, "EIZA") && bn_count("RYR4CX") >= 2 && bn_count("AFR61JK") == 1);

    pick("BAW837"); /* it is on a stand at EIZB */
    CHECK(strcmp(sbc_at(tab()->c), "EIZA") == 0); /* that is still in view */
    look(2, 2.5);
    CHECK(strcmp(sbc_at(tab()->c), "EIZB") == 0);
    ctl_write(tab(), "push ");
    bn_frames(3);
    click(along(b, "K"));
    CHECK(tab()->planned == 1 && tab()->plan.npt > 1 && sbx_dist_ft(tab()->plan.pt[0], desk_at_no(2, -2050, -540)) < 60.0);
    printf("at EIZB: %s, %.0f ft\n", tab()->line, tab()->plan.length_ft);
    shot("places-push");
    n = strlen(tab()->line);
    /* the map goes to another airport: what is there is not for this aircraft */
    look(1, 2.5);
    click(along(a, "G"));
    CHECK(strlen(tab()->line) == n && strcmp(sbc_at(tab()->c), "EIZA") == 0);
    ctl_write(tab(), "");
    ctl_select(tab(), 0, 0);
    bn_wait(0.5);

    /* a new aircraft on a stand: the name of the stand says where */
    {
        const int s = sbx_apt_find(a, SBX_PARKING, "101", NULL);
        const int sent = desk_sent();
        CHECK(s >= 0);
        tab()->side = SIDE_ADD;
        bn_wait(0.5); /* the form begins as it likes */
        tab()->add_how = ADD_STAND;
        bn_wait(0.5);
        if (s >= 0)
            click(a->s[s].pt[0]);
        bn_wait(0.5);
        CHECK(desk_sent() > sent && strstr(desk_last(), "@eiza/101") != NULL);
        printf("added: %s\n", desk_last());
        tab()->add_how = ADD_FINAL;
        look(1, 20.0);
        click(desk_at_no(1, 40000, 2600));
        bn_wait(0.5);
        CHECK(strstr(desk_last(), " eiza/28r ") != NULL);
        printf("added: %s\n", desk_last());
        tab()->side = SIDE_AIRCRAFT;
    }
    bn_close();
}

/* An airport changes, leaves and comes back while a route is drawn over its surfaces, and the session gets another first one. */
static void comes_and_goes(void)
{
    const sbx_apt *a = desk_apt_no(1);
    v2_sbx_airport *r;
    uint32_t gen;
    int i;
    many(1360, 860, 3, 16);
    pick("RYR4CX");
    look(1, 2.5);
    ctl_write(tab(), "taxi ");
    bn_frames(3);
    click(along(a, "G"));
    CHECK(tab()->planned == 1 && tab()->ways != NULL);
    /* another file of it, in the middle of drawing */
    gen = sbc_airport_gen(tab()->c, "EIZA");
    bn_move((float)x_of(tab()->c, along(a, "G")), (float)y_of(tab()->c, along(a, "G")));
    bn_press(0, 1);
    bn_frames(2);
    r = desk_add("EIZA", a, 1);
    CHECK(r != NULL);
    desk_tell();
    for (i = 0; i < 30; i++) {
        bn_move((float)x_of(tab()->c, along(a, "G")) + (float)i, (float)y_of(tab()->c, along(a, "G")) + (float)i);
        bn_frames(2);
    }
    bn_press(0, 0);
    bn_wait(0.5);
    CHECK(sbc_airport_gen(tab()->c, "EIZA") != gen && sbc_airports(tab()->c) == 3);
    ctl_write(tab(), "taxi ");
    bn_wait(0.6);
    click(along(a, "G"));
    CHECK(tab()->planned == 1 && tab()->plan.npt > 1);
    /* it leaves the session */
    desk_drop("EIZA");
    desk_tell();
    bn_wait(1.0);
    CHECK(sbc_airports(tab()->c) == 2 && sbc_apt(tab()->c, "EIZA") == NULL && tab()->ways == NULL);
    CHECK(strcmp(sbc_at(tab()->c), "EIZA") != 0);
    click(along(a, "G")); /* over nothing */
    bn_wait(0.6);
    ctl_write(tab(), "");
    /* and is there again */
    (void)desk_add("EIZA", a, 1);
    desk_tell();
    bn_wait(1.0);
    CHECK(sbc_airports(tab()->c) == 3 && sbc_apt(tab()->c, "EIZA") != NULL);
    pick("RYR4CX");
    look(1, 2.5);
    ctl_write(tab(), "taxi ");
    bn_wait(0.6);
    click(along(a, "G"));
    CHECK(tab()->planned == 1 && tab()->plan.npt > 1 && strcmp(sbc_at(tab()->c), "EIZA") == 0);
    /* the session's first airport is another one now: the others are put on the map again */
    desk_drop("EIZB");
    desk_airport(desk_apt_no(2));
    gw_copy(desk_session[0].icao, sizeof desk_session[0].icao, "EIZB");
    desk_tell();
    bn_wait(1.5);
    CHECK(strcmp(sbc_airport_no(tab()->c, 0), "EIZB") == 0 && sbc_apt(tab()->c, "EIZA") != NULL);
    CHECK(strcmp(sbc_at(tab()->c), "EIZB") == 0 && tab()->sel == 0); /* the map goes there */
    pick("RYR4CX");
    look(1, 2.5);
    ctl_write(tab(), "taxi ");
    bn_wait(0.6);
    click(along(a, "G"));
    CHECK(tab()->planned == 1 && tab()->plan.npt > 1);
    /* and its layouts are gone */
    desk_drop("EIZA");
    desk_airport(NULL);
    desk_tell();
    bn_wait(1.0);
    CHECK(sbc_apt(tab()->c, "EIZA") == NULL && sbc_apt(tab()->c, "EIZB") == NULL && tab()->ways == NULL);
    bn_close();
}

/* The names that are offered are those near the airport of the aircraft selected; without one near the airport that the map is at. */
static void names_near(const sbx_nav *n, int place, int select, char first[16])
{
    const unsigned aids = 1u << SBX_NV_VOR | 1u << SBX_NV_DME | 1u << SBX_NV_NDB;
    const sct_hint *h = &tab()->hint;
    uint32_t at[SCT_OFFERS];
    sbx_pt mid;
    size_t i, k, want;
    ctl_write(tab(), "");
    ctl_select(tab(), 0, 0);
    look(place, 3.0);
    for (i = 0; select && i < tab()->v->nac; i++)
        if (strcmp(tab()->v->ac[i].at, desk_apt_no(place)->icao) == 0 && !tab()->v->ac[i].on_ground)
            ctl_pick(tab(), tab()->v->ac[i].session);
    bn_wait(0.5);
    CHECK((tab()->sel != 0) == select);
    if (select)
        look((place + 1) % 4, 3.0); /* wherever the map is */
    CHECK(select == (strcmp(tab()->ground.at, desk_apt_no(place)->icao) != 0) && strcmp(tab()->icao, desk_apt_no(place)->icao) == 0);
    ctl_write(tab(), select ? "dct " : "EIN12A, dct ");
    bn_frames(3);
    CHECK(sbx_apt_centre(desk_apt_no(place), &mid) == 0);
    want = sbx_nav_complete(n, "", mid, desk_apt_no(place)->icao, aids, at, SCT_OFFERS);
    for (i = k = 0; i < h->n; i++)
        if (strcmp(h->v[i].note, T(gui_sweatbox_offer_plan_fix)) != 0 && k < want) {
            const char *id = sbx_nav_point(n, at[k++])->id;
            CHECK(strncasecmp(h->v[i].text, id, strlen(id)) == 0);
            if (k == 1u)
                snprintf(first, 16, "%s", id);
        }
    CHECK(k > 0);
    ctl_write(tab(), "");
    ctl_select(tab(), 0, 0);
}

/* Fixes stay where they are, and can be clicked, when the map's plane is another one than when they were put on it. */
static void fixes_elsewhere(void)
{
    const sbx_nav *n = nav_world();
    size_t i;
    int k, seen = 0, clicked = 0;
    buf b;
    many(1360, 860, 4, 16);
    buf_init(&b, SBX_NAV_FILE_MAX);
    CHECK(sbx_nav_write(n, &b) == 0);
    desk_shelve(V2_SBX_F_NAVDATA, "XXDB 2601", (const char *)b.p, b.len);
    CHECK(desk_navdata("XXDB 2601", 0) == 0);
    buf_free(&b);
    bn_wait(1.0);
    {
        char a[16] = "", c[16] = "", d[16] = "";
        names_near(n, 0, 1, a);
        names_near(n, 2, 1, c);
        names_near(n, 2, 0, d);
        printf("the nearest navaid: %s at %s, %s at %s\n", a, desk_apt_no(0)->icao, c, desk_apt_no(2)->icao);
        CHECK(strcmp(a, c) != 0 && strcmp(c, d) == 0);
    }
    tab()->nav->layers = SBN_FIXES | SBN_NAVAIDS | SBN_AIRWAYS;
    look(0, 60.0);
    pick("DLH4WN");
    look(2, 60.0); /* with that the plane goes there, */
    for (k = 0; k < 12; k++) { /* and most of the way back by hand */
        const sbx_pt to = desk_at_no(0, 0, 0);
        const float dx = 40.0f * (x_of(tab()->c, to) > 680.0 ? -1.0f : 1.0f), dy = 25.0f * (y_of(tab()->c, to) > 400.0 ? -1.0f : 1.0f);
        if (off_by(tab()->c, to, 680.0, 400.0) > 60.0)
            bn_drag(680.0f, 400.0f, 680.0f + dx, 400.0f + dy);
        bn_wait(0.2);
    }
    CHECK(off_by(tab()->c, desk_at_no(0, 0, 0), 680.0, 400.0) < 500.0);
    CHECK(hypot(sbc_xy(tab()->c, desk_at_no(0, 0, 0)).x, sbc_xy(tab()->c, desk_at_no(0, 0, 0)).y) > 1000.0); /* the plane is another one */
    ctl_write(tab(), "dct ");
    bn_wait(0.5);
    for (i = 0; i < sbx_nav_points(n); i++) {
        const sbx_nav_pt *p = sbx_nav_point(n, (uint32_t)i);
        const double x = x_of(tab()->c, p->pos), y = y_of(tab()->c, p->pos);
        bn_text t;
        char line[40];
        size_t j;
        if (sbx_nav_named(n, p->id) > 1u || x < 320.0 || x > 1000.0 || y < 110.0 || y > 700.0 || !bn_find(p->id, 1, 0, &t))
            continue;
        seen++;
        CHECK(fabs((double)(t.r.x + t.r.w / 2.0f) - x) < 60.0 && fabs((double)(t.r.y + t.r.h / 2.0f) - y) < 40.0);
        if (clicked == 3)
            continue;
        bn_click((float)x, (float)y);
        snprintf(line, sizeof line, "dct %s", p->id);
        for (j = 0; line[j] != '\0'; j++)
            line[j] = (char)(line[j] >= 'A' && line[j] <= 'Z' ? line[j] - 'A' + 'a' : line[j]);
        clicked += strncmp(tab()->line, line, strlen(line)) == 0;
        CHECK(strncmp(tab()->line, line, strlen(line)) == 0);
        ctl_write(tab(), "dct ");
        bn_wait(0.6);
    }
    printf("%d fixes on a plane that has moved, %d clicked\n", seen, clicked);
    CHECK(seen > 5 && clicked == 3);
    shot("places-fixes");
    sbx_nav_drop(n);
    bn_close();
}

/* A ring says which airport it is: it has its code, or it is not there. */
static void every_ring_named(void)
{
    const sbv_view *v = sbc_view(tab()->c);
    size_t i;
    for (i = 0; i < tab()->v->nairports; i++) {
        const sbxc_airport *a = &tab()->v->airports[i];
        sbx_pt p;
        double x, y;
        const char *at;
        bn_text t;
        int k, n;
        p.lat = a->r.lat_e7 * 1e-7;
        p.lon = a->r.lon_e7 * 1e-7;
        x = x_of(tab()->c, p);
        y = y_of(tab()->c, p);
        if (!sbc_is_ring(tab()->c, a->r.icao) || x < (double)v->x + 8.0 || y < (double)v->y + 8.0 || x > (double)(v->x + v->w) - 8.0 || y > (double)(v->y + v->h) - 8.0)
            continue;
        at = sbc_ring_at(tab()->c, (float)x, (float)y);
        if (a->r.aircraft == 0 && !a->r.worked && (at == NULL || strcmp(at, a->r.icao) != 0))
            continue; /* nobody is there */
        for (k = n = 0; bn_find(a->r.icao, 1, k, &t); k++) /* the bar and the list have codes, too */
            n += t.r.x > v->x && t.r.y > v->y && t.r.x < v->x + v->w && t.r.y < v->y + v->h && hypot((double)(t.r.x + t.r.w / 2.0f) - x, (double)(t.r.y + t.r.h / 2.0f) - y) < 160.0;
        if (n != 1)
            printf("%s at %.0f, %.0f has its code %d times\n", a->r.icao, x, y, n);
        CHECK(n == 1);
    }
}

/* From far away: each a ring with its code, what happens there below it; a double click goes there. */
static void rings(void)
{
    static const int size[3][2] = {{900, 560}, {1360, 860}, {2560, 1440}};
    static const double across[] = {500, 120, 40, 22, 12, 6};
    char z[80];
    int i, k;
    for (i = 0; i < 3; i++) {
        many(size[i][0], size[i][1], 12, 16);
        neighbour("EIYA", 6.0, -3.0, 1);
        neighbour("EIYB", -9.0, 5.0, 0);
        (void)desk_add("EIYC", NULL, 1); /* its layout is still to come */
        desk_more[desk_nmore - 1].r.lat_e7 = (int32_t)(beside(-30.0, 25.0).lat * 1e7);
        desk_more[desk_nmore - 1].r.lon_e7 = (int32_t)(beside(-30.0, 25.0).lon * 1e7);
        desk_tell();
        bn_wait(1.0);
        for (k = 0; k < 6; k++) {
            sbc_look(tab()->c, beside(2.0, -1.0), across[k]);
            bn_wait(1.0);
            snprintf(z, sizeof z, "places-%d-%g", size[i][0], across[k]);
            shot(z);
            CHECK(bn_crossed() == 0 && strcmp(sbc_at(tab()->c), "EIZZ") == 0);
            every_ring_named();
        }
        ctl_fit_all(tab(), 0);
        bn_wait(1.0);
        snprintf(z, sizeof z, "places-%d-all", size[i][0]);
        shot(z);
        CHECK(bn_crossed() == 0 && bn_cut_text() == 0);
        every_ring_named();
        for (k = 0; k < 12; k++)
            CHECK(bn_count(desk_apt_no(k)->icao) >= 1);
        /* their aircraft on the ground are in the ring, those in the air on the map */
        CHECK(bn_sees(bn_fill(TN(gui_sweatbox_map_ring_waiting, 1), 1)));
        /* there and back */
        bn_move((float)x_of(tab()->c, desk_at_no(9, 0, 0)), (float)y_of(tab()->c, desk_at_no(9, 0, 0)));
        bn_wait(0.5);
        CHECK(bn_sees(bn_fill(T(gui_sweatbox_map_ring_go), "EIZI")));
        CHECK(bn_crossed() == 0);
        click(desk_at_no(9, 0, 0));
        CHECK(strcmp(sbc_at(tab()->c), "EIZZ") == 0); /* one click does nothing */
        bn_wait(1.0);
        click(desk_at_no(9, 0, 0));
        click(desk_at_no(9, 0, 0));
        bn_wait(1.0);
        CHECK(strcmp(sbc_at(tab()->c), "EIZI") == 0 && bn_count("28R") == 1 && fabs(x_of(tab()->c, desk_at_no(9, 0, 0)) - (double)(sbc_view(tab()->c)->x + sbc_view(tab()->c)->w / 2.0f)) < 60.0);
        snprintf(z, sizeof z, "places-%d-there", size[i][0]);
        shot(z);
        bn_close();
    }
}

/* What a frame costs with 16 large airports in view, each as large as Dublin, everything moving. Printed: the machine's speed is no test. */
static void costs(int w, int h)
{
    static const double across[] = {500.0, 100.0, 40.0, 24.0, 16.0, 14.0, 4.0};
    static sbx_apt big;
    sbx_apt a;
    sbx_pt mid;
    buf b;
    char t[4096];
    size_t n;
    int i, k;
    FILE *f = fopen("docs/examples/sweatbox/EIDW.airport.json", "rb");
    CHECK(f != NULL);
    buf_init(&b, SBX_FILE_MAX);
    while (f != NULL && (n = fread(t, 1, sizeof t, f)) > 0)
        buf_put(&b, t, n);
    if (f != NULL)
        fclose(f);
    CHECK(sbx_airport_read(slice_make(b.p, b.len), &big, NULL, NULL) == 0 && sbx_apt_centre(&big, &mid) == 0);
    buf_free(&b);
    many(w, h, 1, 120);
    for (i = 1; i < DESK_PLACES; i++) {
        char icao[8];
        snprintf(icao, sizeof icao, "EIX%c", 'A' + i);
        placed(&a, &big, icao, mid, beside(6.0 * (i % 4 - 1.5), 5.0 * (i / 4 - 1.5)));
        CHECK(desk_add(icao, &a, 1) != NULL);
        sbx_apt_free(&a);
    }
    placed(&a, &big, "EIZZ", mid, beside(-9.0, -7.5));
    desk_airport(&a);
    sbx_apt_free(&a);
    desk_tell();
    bn_wait(3.0);
    CHECK(sbc_airports(tab()->c) == DESK_PLACES);
    for (k = 0; k < (int)(sizeof across / sizeof across[0]); k++) {
        double best = 1e9;
        int pass, fr, full = 0;
        for (pass = 0; pass < 5; pass++) {
            const clock_t from = clock();
            for (fr = 0; fr < 60; fr++) {
                sbc_look(tab()->c, beside(across[k] / 60.0 / 4.0 * fr, 0), across[k]);
                bn_frames(1);
                (void)bn_vertices();
            }
            best = fmin(best, 1000.0 * (double)(clock() - from) / CLOCKS_PER_SEC / 60.0);
        }
        for (i = 0; i < (int)sbc_airports(tab()->c); i++)
            full += !sbc_is_ring(tab()->c, sbc_airport_no(tab()->c, (size_t)i));
        printf("%d x %d, 16 large airports, 120 aircraft, %3.0f NM: %.2f ms a frame, %u vertices, %d of them not as rings\n", w, h, across[k], best,
               (unsigned)bn_vertices(), full);
        snprintf(t, sizeof t, "places-large-%d-%g", w, across[k]);
        shot(t);
    }
    bn_close();
    sbx_apt_free(&big);
}

void several_airports(const char *dir)
{
    shots = dir;
    told_of_all();
    by_command();
    of_the_first();
    who_made_it();
    as_if_alone();
    no_jump();
    at_which();
    small();
    whose();
    at_two();
    comes_and_goes();
    fixes_elsewhere();
    rings();
    costs(1360, 860);
    costs(2560, 1440);
}
