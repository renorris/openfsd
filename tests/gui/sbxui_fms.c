/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation in the Control tab, at the invented airport XXDB (tests/unit/nav_world.h) with the real simulation: the page
 * "Navigation data" from the first import to removing it, the points on the map, the flight plan of an aircraft and the
 * line that it flies, choosing departures, arrivals and approaches with a look at them first, and fixes by clicking,
 * dragging and typing. SBXUI_ONLY=page runs the page alone, SBXUI_ONLY=fms the rest. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "bench.h"
#include "desk.h"
#include "gui/input.h"
#include "gui/platform.h"
#include "gui/sbxact.h"
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"
#include "sbxui.h"
#include "sweatbox/native.h"
#include "text/gui.h"
#include "text/sweatbox.h"
#include "../unit/nav_world.h"

#define XPLANE "tests/fixtures/sweatbox/nav/xplane"
#define ARINC "tests/fixtures/sweatbox/nav/arinc424.txt"

static const char *shots;
static sbx_apt apt;

static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

static void shot(const char *name)
{
    char z[600];
    CHECK(bn_cut_text() == 0);
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/fms-%s.png", shots, name);
    (void)bn_shot(z);
}

/* A picture, and nothing on it is cut off or written over something else. */
/* The names on the map: none on a line that is flown, and none on another one or on an aircraft's label. */
typedef struct {
    const char *shot;
    struct nk_rect r[400];
    int boxed[400];
    size_t n;
    int on_line, over;
} names;

static void a_name(void *ud, uint64_t key, struct nk_rect r, int boxed)
{
    names *k = ud;
    (void)key;
    if (k->n < sizeof k->r / sizeof k->r[0]) {
        k->r[k->n] = r;
        k->boxed[k->n++] = boxed;
    }
}

static void a_line(void *ud, float x0, float y0, float x1, float y1)
{
    names *k = ud;
    size_t i;
    for (i = 0; i < k->n; i++) {
        sbv_rect r;
        r.x = k->r[i].x + 1.0f;
        r.y = k->r[i].y + 1.0f;
        r.w = k->r[i].w - 2.0f;
        r.h = k->r[i].h - 2.0f;
        if (!k->boxed[i] && sbv_band_meets((double)x0, (double)y0, (double)x1, (double)y1, 0.5, r)) {
            printf("%s: a name at %.0f,%.0f is on a line\n", k->shot, (double)r.x, (double)r.y);
            k->on_line++;
        }
    }
}

static void tidy(const char *shot_name)
{
    static names k;
    size_t i, j;
    const ctl *t = sbw_tab_state(bn_w, SBW_CONTROL);
    memset(&k, 0, sizeof k);
    k.shot = shot_name;
    sbc_each_tag(t->c, a_name, &k);
    sbc_each_beside(t->c, a_line, &k);
    for (i = 0; i < k.n; i++)
        for (j = 0; j < i; j++)
            if (k.r[i].x + 1.0f < k.r[j].x + k.r[j].w && k.r[j].x + 1.0f < k.r[i].x + k.r[i].w && k.r[i].y + 1.0f < k.r[j].y + k.r[j].h &&
                k.r[j].y + 1.0f < k.r[i].y + k.r[i].h) {
                printf("%s: two names at %.0f,%.0f\n", shot_name, (double)k.r[i].x, (double)k.r[i].y);
                k.over++;
            }
    CHECK(k.on_line == 0 && k.over == 0);
}

static void clean(const char *name)
{
    /* the pages; for the panel there is a part of its own */
    int cut = bn_cut_text(), crossed = bn_crossed(), even = tab()->desk == DESK_SHUT || control_in_line();
    if (cut || crossed || !even)
        printf("%s: %d cut, %d crossed%s\n", name, cut, crossed, even ? "" : ", not in line");
    CHECK(cut == 0 && crossed == 0 && even);
    tidy(name);
    shot(name);
}

static int owner_only(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && (st.st_mode & 077) == 0;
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

static sbx_pt fix(const char *id)
{
    const sbx_nav *n = nav_world();
    sbx_pt at = {NAV_WORLD_LAT, NAV_WORLD_LON};
    uint32_t i = sbx_nav_find(n, id, at, "XXDB", 0);
    CHECK(i != SBX_NAV_NONE);
    if (i != SBX_NAV_NONE)
        at = sbx_nav_point(n, i)->pos;
    sbx_nav_drop(n);
    return at;
}

/* The session at XXDB, flown by the real simulation. */
static void session(double speed)
{
    char err[200] = "";
    v2_sbx_session *s;
    desk_scene(0);
    desk_fly(speed);
    CHECK(sbx_sim_set_airport(desk_sim(), &apt, err, sizeof err) == 0);
    s = &desk_session[0];
    gw_copy(s->icao, sizeof s->icao, apt.icao);
    gw_copy(s->airport, sizeof s->airport, apt.icao);
    gw_copy(s->name, sizeof s->name, "Lesson");
    desk_airport(&apt);
}

/* As a person does it: a button that appeared this moment, together with news from the server, is not taken for one that was read. */
static int press(const char *z)
{
    bn_wait(0.4);
    return bn_click_on(z);
}

static void nap(void)
{
    struct timespec t = {0, 2000000};
    (void)nanosleep(&t, NULL);
}

static void import_done(void)
{
    int i;
    for (i = 0; i < 3000 && ctl_nav_busy(tab()); i++) {
        nap();
        bn_frames(1);
    }
    CHECK(!ctl_nav_busy(tab()));
    bn_wait(0.5);
}

static void away(void) /* the mouse, to where nothing is */
{
    bn_move(500.0f, 500.0f);
    bn_frames(3);
}

/* Every place to import from has its button: this is the one of that path. 1 when all of it is done by this one click. */
static int import_from(const char *path)
{
    const char *label = T(gui_sweatbox_navdata_import), *leaf = strrchr(path, '/');
    bn_text row, x;
    int i, ok = 0;
    bn_frames(1);
    for (i = 0; !ok && bn_find(leaf, 0, i, &row); i++) /* the first folders of a long one are left out */
        ok = strcmp(row.text + strlen(row.text) - strlen(leaf), leaf) == 0;
    CHECK(ok);
    for (i = 0; bn_find(label, 1, i, &x) && fabsf(x.r.y - row.r.y) > 4.0f; i++) {}
    CHECK(bn_find(label, 1, i, &x));
    if (!bn_find(label, 1, i, &x))
        return 0;
    bn_click(x.r.x + 5.0f, x.r.y + 5.0f);
    import_done();
    return tab()->nav->done[0] != '\0' && strcmp(tab()->nav->path, path) == 0;
}

static void hear(void *ctx, const char *line) { gw_copy(ctx, 400, line); }

static void add(const char *line)
{
    char last[400] = "";
    int ok = sbx_sim_command(desk_sim(), 0, line, hear, last) == 0;
    CHECK(ok);
    if (last[0] || !ok)
        printf("%s: %s\n", line, last);
    bn_wait(1.5);
}

static void say(const char *line)
{
    if (tab()->desk != DESK_SHUT) /* a page has no command line */
        ctl_say(tab(), 0, line);
    else {
        ctl_write(tab(), "");
        bn_frames(2);
        bn_type(line);
        bn_key(NK_KEY_ENTER);
    }
    bn_wait(1.5);
}

/* The mouse goes to the which-th place with this name; its row then has what can be done with it. */
static void on_row(const char *name, int which)
{
    bn_text x;
    CHECK(bn_find(name, 1, which, &x));
    bn_move(x.r.x + 6.0f, x.r.y + 6.0f);
    bn_wait(0.6); /* a person has to see its buttons first, and the window counts on that */
}

/* From no data to a session that flies by it, with the window's own import; then all of it is taken away again. */
static void pages(void)
{
    const v2_sbx_session *s = &desk_session[0];
    char file[600];
    int i, sent;
    size_t n;
    snprintf(file, sizeof file, "%s/sweatbox.conf", getenv("HOME"));
    bn_open(1360, 800, 1.0f, file);
    session(1.0);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    /* the map's button for the layers says what is missing, and leads to the page */
    CHECK(!bn_says(bn_fill(T(gui_sweatbox_navdata_offer), "XXDB")));
    CHECK(press(T(gui_sweatbox_navigation_layers)));
    bn_frames(3);
    CHECK(bn_says(bn_fill(T(gui_sweatbox_navdata_offer), "XXDB")));
    clean("offer");
    CHECK(press(bn_ask(T(gui_sweatbox_navdata_offer_page))));
    bn_frames(3);
    CHECK(tab()->desk == DESK_NAVDATA && !tab()->nav->layers_open && bn_says(bn_fill(T(gui_sweatbox_navdata_session_none), "XXDB")));
    /* something that is no navigation data: the reason, and nothing is sent */
    sbw_drop(bn_w, "tests/fixtures/sweatbox/nav/gen.py");
    import_done();
    CHECK(tab()->desk == DESK_NAVDATA && desk_sent() == 0);
    sbw_drop(bn_w, XPLANE);
    import_done();
    CHECK(bn_sees("2601") && bn_says(bn_fill(T(gui_sweatbox_navdata_expired), "2026-02-18")) && bn_says(T(gui_sweatbox_navdata_expired_text)));
    CHECK(desk_sent() == 0);
    clean("read");
    CHECK(import_from(XPLANE));
    bn_wait(1.0);
    CHECK(strcmp(desk_last(), "navdata AIRAC 2601") == 0 && strcmp(s->navdata, "AIRAC 2601") == 0);
    CHECK(desk_shelf(V2_SBX_F_NAVDATA, "AIRAC 2601", &n) != NULL && n > 1000u);
    CHECK(bn_says(T(gui_sweatbox_navdata_for_all)) && bn_says(bn_fill(T(gui_sweatbox_navdata_done), "AIRAC 2601")));
    CHECK(tab()->nav->from == NAV_OWN && tab()->nav->set != NULL);
    CHECK(strcmp(sbw_conf(bn_w, "navdata.source"), XPLANE) == 0);
    on_row("AIRAC 2601", 1);
    CHECK(bn_sees(T(gui_sweatbox_desk_delete)));
    clean("imported");
    /* off, and on again with one click, without another upload: from the list and on the map */
    CHECK(press(T(gui_sweatbox_navdata_off)));
    bn_wait(0.5);
    CHECK(strcmp(desk_last(), "navdata off") == 0 && s->navdata[0] == '\0');
    bn_chord(GK_ESC, 0);
    bn_wait(0.5);
    CHECK(tab()->desk == DESK_SHUT);
    CHECK(press(T(gui_sweatbox_navigation_layers)));
    bn_frames(3);
    clean("offer-kept");
    CHECK(press(bn_fill(T(gui_sweatbox_navdata_offer_kept), "AIRAC 2601")));
    bn_wait(0.5);
    CHECK(strcmp(desk_last(), "navdata AIRAC 2601") == 0 && strcmp(s->navdata, "AIRAC 2601") == 0 && strcmp(desk_line(-2), "navdata off") == 0);
    CHECK(!bn_says(bn_fill(T(gui_sweatbox_navdata_offer), "XXDB")));
    /* it is kept in the settings folder, for its owner alone; and can be removed */
    snprintf(file, sizeof file, "%s/navdata", sbw_dir(bn_w));
    CHECK(owner_only(file) && nvk_count(tab()->nav->keep) == 1);
    tab()->desk = DESK_NAVDATA;
    bn_frames(3);
    on_row("AIRAC 2601", 0);
    CHECK(press(T(gui_sweatbox_navdata_remove)));
    bn_wait(0.5);
    clean("remove");
    CHECK(press(T(gui_sweatbox_navdata_remove)));
    bn_wait(0.5);
    CHECK(nvk_count(tab()->nav->keep) == 0 && tab()->nav->from == NAV_SERVER);
    on_row("AIRAC 2601", 0);
    CHECK(press(T(gui_sweatbox_desk_delete)));
    bn_wait(0.5);
    CHECK(press(T(gui_sweatbox_desk_remove_yes)));
    bn_wait(0.5);
    CHECK(strcmp(desk_last(), "rm navdata AIRAC 2601") == 0);
    sbw_drop(bn_w, ARINC);
    import_done();
    CHECK(import_from(ARINC));
    bn_wait(1.0);
    on_row("AIRAC 2601", 1);
    clean("arinc");
    /* another day: where the data is was not forgotten, so one click does it */
    snprintf(file, sizeof file, "%s/sweatbox.conf", getenv("HOME"));
    bn_close();
    bn_open(1360, 800, 1.0f, file);
    session(1.0);
    CHECK(desk_navdata("", 0) == 0);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    tab()->desk = DESK_NAVDATA;
    bn_frames(3);
    import_done();
    CHECK(strcmp(tab()->nav->path, ARINC) == 0);
    CHECK(import_from(ARINC));
    bn_wait(1.0);
    CHECK(desk_session[0].navdata[0] != '\0');
    /* one that is kept, sent again over a slow line: its row says how far that is */
    bn_wait(0.5);
    say("rm navdata AIRAC 2601");
    CHECK(desk_navdata("", 0) == 0);
    bn_wait(0.5);
    desk_full = 1;
    CHECK(press(T(gui_sweatbox_desk_use)));
    bn_wait(0.5);
    CHECK(bn_says(bn_fill(T(gui_sweatbox_desk_sending), "AIRAC 2601", 0)) && s->navdata[0] == '\0');
    CHECK(bn_says(T(gui_sweatbox_off_sending))); /* its button is still there, but grey */
    clean("sending");
    desk_full = 0;
    bn_wait(1.5);
    CHECK(!bn_says(bn_fill(T(gui_sweatbox_desk_sending), "AIRAC 2601", 0)) && strcmp(s->navdata, "AIRAC 2601") == 0);
    /* an administrator sees and may delete those of others too, also of the same name: never their own by mistake */
    for (i = 0; i < 2; i++) {
        v2_sbx_file *o = &desk_file[desk_files++];
        memset(o, 0, sizeof *o);
        o->kind = V2_SBX_F_NAVDATA;
        o->mine = 1;
        o->owner_cid = 1000002u;
        o->size = 900000;
        gw_copy(o->owner, sizeof o->owner, "SBX2");
        gw_copy(o->name, sizeof o->name, i == 0 ? "AIRAC 2601" : "XXNB 2601");
        if (i == 0) {
            gw_copy(o->icao, sizeof o->icao, "XXDB");
            gw_copy(o->source, sizeof o->source, "ARINC 424");
        } else
            o->closed = 1;
    }
    desk_tell();
    bn_wait(1.0);
    bn_move(600.0f, 500.0f);
    bn_wheel(-20.0f); /* to the page's end */
    bn_wait(0.3);
    /* each row says what can be done with it while the mouse is there: the user's own is the second (below the kept one) */
    CHECK(bn_count("AIRAC 2601") == 3 && bn_count("XXNB 2601") == 1 && bn_count(T(gui_sweatbox_desk_use)) == 0);
    on_row("AIRAC 2601", 1);
    CHECK(bn_count(T(gui_sweatbox_desk_delete)) == 1);
    on_row("AIRAC 2601", 2);
    CHECK(bn_count(T(gui_sweatbox_desk_delete)) == 1);
    clean("administrator");
    for (i = 0; i < 2; i++) {
        on_row(i == 0 ? "AIRAC 2601" : "XXNB 2601", i == 0 ? 2 : 0);
        CHECK(press(T(gui_sweatbox_desk_delete)));
        bn_wait(0.5);
        CHECK(bn_says(bn_fill(T(gui_sweatbox_navdata_delete_other), i == 0 ? "AIRAC 2601" : "XXNB 2601", "SBX2")));
        if (i == 0)
            clean("delete-other");
        CHECK(press(T(gui_sweatbox_desk_remove_yes)));
        bn_wait(0.5);
        CHECK(strcmp(desk_last(), i == 0 ? "rm navdata AIRAC 2601 @1000002" : "rm navdata XXNB 2601 @1000002") == 0);
    }
    /* an operator who is no administrator: neither helps, so neither is there */
    desk_file[desk_files - 1].mine = desk_file[desk_files - 2].mine = 0;
    desk_tell();
    bn_wait(1.0);
    CHECK(bn_count("AIRAC 2601") == 2 && bn_count("XXNB 2601") == 0);
    on_row("AIRAC 2601", 1);
    CHECK(bn_count(T(gui_sweatbox_desk_delete)) == 1);
    /* somebody who only watches: the server gets it, for all, and the session stays as it is */
    CHECK(desk_navdata("", 0) == 0);
    desk_session[0].mine = 0;
    desk_tell();
    bn_wait(1.0);
    sent = desk_sent();
    sbw_drop(bn_w, XPLANE);
    import_done();
    CHECK(import_from(XPLANE));
    bn_wait(1.0);
    CHECK(desk_sent() == sent + 1 && strncmp(desk_last(), "(put) navdata AIRAC 2601", 24) == 0 && s->navdata[0] == '\0');
    CHECK(bn_says(T(gui_sweatbox_navdata_for_all)) && !bn_says(T(gui_sweatbox_navdata_not_sent)));
    clean("watching");
    desk_session[0].mine = 1;
    desk_tell();
    /* a server that takes less than this */
    say("rm navdata AIRAC 2601");
    desk_server.max_navdata = 1000;
    desk_tell();
    bn_wait(1.0);
    sent = desk_sent();
    CHECK(import_from(XPLANE));
    bn_wait(0.3);
    CHECK(desk_sent() == sent && bn_says(T(gui_sweatbox_navdata_not_sent)) && !bn_says(T(gui_sweatbox_navdata_for_all)) && bn_says(T(gui_sweatbox_navdata_too_large)));
    clean("smaller-server");
    /* an earlier server */
    desk_server.max_navdata = 0;
    CHECK(desk_navdata("", 0) == 0);
    bn_wait(0.5);
    CHECK(bn_says(T(gui_sweatbox_navdata_server_old)));
    clean("old-server");
    bn_close();
}

/* No session is needed for an import: the server has it, and the session that is opened then flies by it. */
static void before_a_session(void)
{
    char dir[600];
    size_t n;
    snprintf(dir, sizeof dir, "%s/navdata", getenv("HOME"));
    (void)plat_remove_tree(dir);
    desk_reset();
    desk_scene(0);
    desk_current = 0;
    desk_sessions = 0;
    bn_open(1360, 800, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    bn_wait(0.5);
    tab()->desk = DESK_NAVDATA;
    bn_frames(3);
    sbw_drop(bn_w, XPLANE);
    import_done();
    CHECK(tab()->desk == DESK_NAVDATA && desk_sent() == 0);
    nvi_hold(tab()->nav->imp, 1);
    CHECK(press(T(gui_sweatbox_navdata_import)));
    bn_wait(0.3);
    CHECK(ctl_nav_busy(tab()) && bn_sees_like(bn_fill(T(gui_sweatbox_navdata_making), 0)) && !bn_sees(T(gui_sweatbox_navdata_stop)));
    away();
    clean("making");
    nvi_hold(tab()->nav->imp, 0);
    import_done();
    bn_wait(1.0);
    CHECK(desk_shelf(V2_SBX_F_NAVDATA, "AIRAC 2601", &n) != NULL && strncmp(desk_last(), "(put) navdata AIRAC 2601", 24) == 0);
    CHECK(bn_says(T(gui_sweatbox_navdata_for_all)));
    clean("no-session-imported");
    bn_close();
    (void)plat_remove_tree(dir);
}

/* A copy of the ARINC 424 file, `times` as long, with another cycle in it. */
static void other_file(const char *path, int times, const char *cycle)
{
    static char z[64 * 1024];
    FILE *f = fopen(ARINC, "rb");
    size_t n = f != NULL ? fread(z, 1, sizeof z, f) : 0, i;
    CHECK(n > 0 && n < sizeof z);
    if (f != NULL)
        (void)fclose(f);
    for (i = 0; i + 4u < n; i++)
        if (memcmp(z + i, "2601", 4) == 0)
            memcpy(z + i, cycle, 4);
    f = fopen(path, "wb");
    CHECK(f != NULL);
    if (f == NULL)
        return;
    while (times > 0 && fwrite(z, 1, n, f) == n)
        times--;
    CHECK(times == 0);
    CHECK(fclose(f) == 0);
}

static void world(int closed);

/* Navigraph's zips for all programs are in Downloads. The dialog begins there, with the right one at the top, marked and chosen;
 * and beside a wrong one that was dropped, the right one has its button. */
static void choosing(int w, int h, float scale)
{
    static const char *const ZIP[] = {"active-sky-xp12-2601-r1.zip", "little-navmap-native-2601-r1.zip", "xplane10-native-2601-r1.zip", "xplane11-native-2601-r1.zip",
                                      "xplane12-native-2512-r1.zip", "xplane12-native-2601-r1.zip"};
    const char *right = ZIP[5];
    char dir[600], path[FL_PATH], name[NVI_NAME];
    ctl_nav *n;
    bn_text t, u;
    size_t i;
    desk_reset();
    desk_scene(0);
    bn_open(w, h, scale, "");
    session(1.0);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    tab()->desk = DESK_NAVDATA;
    bn_frames(3);
    n = tab()->nav;
    snprintf(dir, sizeof dir, "%s/Downloads", getenv("HOME"));
    CHECK(plat_mkdir(dir) == 0);
    for (i = 0; i < sizeof ZIP / sizeof ZIP[0]; i++) { /* text in place of a zip: what counts here is the name */
        snprintf(path, sizeof path, "%s/%s", dir, ZIP[i]);
        other_file(path, i == 5, "2601"); /* the others are empty */
    }
    CHECK(press(bn_ask(T(gui_sweatbox_navdata_choose))));
    bn_frames(3);
    CHECK(bn_find(right, 1, 0, &t) && bn_find(T(gui_sweatbox_navdata_open_mark), 1, 0, &u) && fabsf(t.r.y - u.r.y) < 8.0f && u.r.x > t.r.x);
    CHECK(bn_count(T(gui_sweatbox_navdata_open_mark)) == 1);
    for (i = 0; i + 1u < sizeof ZIP / sizeof ZIP[0]; i++)
        CHECK(bn_find(ZIP[i], 1, 0, &u) && u.r.y > t.r.y);
    nvi_zip_name(name, (int64_t)sbw_utc(bn_w));
    CHECK(bn_says(bn_fill(T(gui_sweatbox_navdata_open_hint), name)));
    snprintf(name, sizeof name, "choose-%d", w);
    bn_move(80.0f, (float)h - 20.0f);
    bn_frames(3);
    clean(name);
    bn_type("active"); /* looking for another one: that is the one chosen then */
    bn_frames(2);
    CHECK(bn_sees(ZIP[0]) && !bn_sees(right) && bn_count(T(gui_sweatbox_navdata_open_mark)) == 0);
    bn_key(NK_KEY_ENTER);
    import_done();
    CHECK(fl_join(dir, right, 0, path, sizeof path) == 0); /* as the window has it: without "//" */
    CHECK(nvi_state(n->imp) == NVI_FAILED && bn_says(bn_fill(T(gui_navimport_why_beside), right)));
    CHECK(strcmp(n->source[0], path) == 0 && !bn_sees_like(ZIP[0]) && desk_session[0].navdata[0] == '\0');
    snprintf(name, sizeof name, "page-%d-beside", w);
    clean(name);
    CHECK(bn_count(T(gui_sweatbox_navdata_import)) == 1 && press(T(gui_sweatbox_navdata_import)));
    import_done();
    bn_wait(1.0);
    CHECK(strcmp(desk_session[0].navdata, "AIRAC 2601") == 0 && strcmp(n->path, path) == 0);
    ctl_say(tab(), 0, "navdata off");
    bn_wait(1.0);
    CHECK(desk_session[0].navdata[0] == '\0');
    /* and with nothing but Enter */
    CHECK(press(bn_ask(T(gui_sweatbox_navdata_choose))));
    bn_frames(3);
    bn_key(NK_KEY_ENTER);
    import_done();
    bn_wait(1.0);
    CHECK(strcmp(desk_session[0].navdata, "AIRAC 2601") == 0 && strcmp(n->path, path) == 0);
    bn_close();
    CHECK(plat_remove_tree(dir) == 0);
    snprintf(dir, sizeof dir, "%s/navdata", getenv("HOME"));
    (void)plat_remove_tree(dir);
}

/* The page in every state that it can be in, at each width: its rows end where those of the other pages do, their buttons stand in one
 * column, and nothing is cut off. */
static void states(int w, int h, float scale)
{
    char name[NVI_NAME], deep[600], big[620], old[620], dir[600];
    ctl_nav *n;
    int i;
    snprintf(dir, sizeof dir, "%s/navdata", getenv("HOME"));
    (void)plat_remove_tree(dir);
    snprintf(deep, sizeof deep, "%s/%s", getenv("HOME"), "a folder with a name that is as long as they are in a library of games");
    (void)plat_mkdir(deep);
    snprintf(big, sizeof big, "%s/large file.txt", deep);
    snprintf(old, sizeof old, "%s/old.txt", getenv("HOME"));
    other_file(big, 1500, "2601");
    other_file(old, 1, "2512");
    bn_open(w, h, scale, "");
#define STATE(what) (snprintf(name, sizeof name, "page-%d-%s", w, what), bn_move(80.0f, (float)h - 120.0f), bn_frames(3), clean(name))
    /* no session, and a session without an airport: all the same it can be imported */
    desk_reset();
    desk_scene(0);
    desk_current = 0;
    desk_sessions = 0;
    bn_net(SBW_ONLINE, NULL);
    bn_wait(0.5);
    tab()->desk = DESK_NAVDATA;
    bn_frames(3);
    CHECK(bn_says(T(gui_sweatbox_navdata_navigraph)) && bn_sees(bn_ask(T(gui_sweatbox_navdata_choose))));
    STATE("no-session");
    session(1.0);
    desk_current = 1;
    desk_session[0].icao[0] = desk_session[0].airport[0] = '\0';
    desk_tell();
    bn_wait(1.0);
    CHECK(tab()->menu == MENU_PLACES); /* it asks for one at once */
    bn_chord(GK_ESC, 0);
    tab()->desk = DESK_NAVDATA;
    bn_frames(3);
    CHECK(bn_says(T(gui_sweatbox_navdata_navigraph)) && bn_sees(bn_ask(T(gui_sweatbox_navdata_choose))));
    STATE("no-airport");
    session(1.0);
    desk_tell();
    bn_wait(1.0);
    tab()->desk = DESK_NAVDATA;
    bn_frames(3);
    n = tab()->nav;
    /* nothing is imported, and there is no X-Plane: which file it is */
    nvi_zip_name(name, (int64_t)sbw_utc(bn_w));
    CHECK(n->nsource == 0 && bn_says(T(gui_sweatbox_navdata_navigraph)) && bn_sees(name) && bn_says(bn_fill(T(gui_sweatbox_navdata_session_none), "XXDB")));
    CHECK(bn_sees(bn_ask(T(gui_sweatbox_navdata_choose))) && bn_says(T(gui_sweatbox_navdata_drop)));
    STATE("none");
    /* an error */
    sbw_drop(bn_w, "tests/fixtures/sweatbox/nav/gen.py");
    import_done();
    CHECK(nvi_state(n->imp) == NVI_FAILED && bn_says(nvi_why(n->imp)));
    STATE("error");
    /* it is read, which can be stopped; and its path is too long: the end of that is what matters */
    nvi_hold(n->imp, 1); /* else it is done before a person could press anything */
    sbw_drop(bn_w, big);
    bn_frames(1);
    CHECK(nvi_state(n->imp) == NVI_READING && bn_sees(T(gui_sweatbox_navdata_stop)) && bn_sees_like(bn_fill(T(gui_sweatbox_navdata_reading), 0)));
    CHECK(bn_sees("/large file.txt"));
    snprintf(name, sizeof name, "page-%d-reading", w);
    clean(name);
    bn_wait(0.5);
    CHECK(press(T(gui_sweatbox_navdata_stop)));
    bn_frames(2);
    CHECK(!ctl_nav_busy(tab()) && nvi_state(n->imp) == NVI_NONE && !bn_sees(T(gui_sweatbox_navdata_stop)));
    nvi_hold(n->imp, 0);
    /* imported, with one click from a place that was not the chosen one; the mouse on each row brings the rest up */
    sbw_drop(bn_w, old);
    import_done();
    sbw_drop(bn_w, XPLANE);
    import_done();
    STATE("read");
    CHECK(import_from(old));
    bn_wait(1.0);
    CHECK(strcmp(n->done, "AIRAC 2512") == 0 && strcmp(desk_session[0].navdata, "AIRAC 2512") == 0 && n->from == NAV_OWN);
    STATE("imported");
    for (i = 0; i < 2; i++) {
        on_row("AIRAC 2512", i);
        CHECK(bn_sees(T(gui_sweatbox_desk_in_use)) && bn_sees(i == 0 ? T(gui_sweatbox_navdata_remove) : T(gui_sweatbox_desk_delete)));
        snprintf(name, sizeof name, "page-%d-imported-row-%d", w, i);
        clean(name);
    }
    /* the session flies by another account's, and what this computer has is of an older cycle */
    world(1);
    bn_wait(1.0);
    CHECK(n->from == NAV_OTHER_CYCLE && bn_says(bn_fill(T(gui_sweatbox_navdata_map_other), "2512")));
    STATE("older");
    bn_move(600.0f, (float)h / 2.0f);
    bn_wheel(-20.0f); /* to the page's end */
    bn_wait(0.3);
    for (i = 0; i < 2; i++) {
        on_row("AIRAC 2512", i);
        CHECK(bn_sees(i == 0 ? T(gui_sweatbox_navdata_remove) : T(gui_sweatbox_desk_delete)));
        snprintf(name, sizeof name, "page-%d-older-row-%d", w, i);
        clean(name);
    }
    /* an X-Plane is there, with data of its own and data that was added: a place each below what was used last, and what it is at the
     * end of its row */
    for (i = 0; i < 4; i++) {
        static const char *const IN[4] = {"", "/Custom Data", "/Resources", "/Resources/default data"};
        snprintf(dir, sizeof dir, "%s/X-Plane 12%s", getenv("HOME"), IN[i]);
        CHECK(plat_mkdir(dir) == 0);
        if (i == 0 || i == 2)
            continue;
        snprintf(big, sizeof big, "%s/earth_fix.dat", dir);
        other_file(big, 1, "2601");
    }
    n->looked = n->nsource = 0;
    n->path[0] = '\0';
    bn_frames(3);
    CHECK(n->nsource == 3 && bn_sees(T(gui_sweatbox_navdata_source_last)) && bn_sees("/X-Plane 12/Custom Data") && bn_sees("/X-Plane 12/Resources/default data"));
    CHECK(bn_sees(T(gui_sweatbox_navdata_source_own)) && bn_sees(T(gui_sweatbox_navdata_source_came)));
    STATE("found");
#undef STATE
    bn_close();
    snprintf(dir, sizeof dir, "%s/X-Plane 12", getenv("HOME"));
    (void)plat_remove_tree(dir);
    snprintf(dir, sizeof dir, "%s/navdata", getenv("HOME"));
    (void)plat_remove_tree(deep);
    (void)remove(old);
    (void)plat_remove_tree(dir);
}

/* The invented world as the session's data, which the server sends (closed: does not). */
static void world_of(const sbx_nav *n, int closed)
{
    buf b;
    CHECK(n != NULL);
    buf_init(&b, SBX_NAV_FILE_MAX);
    CHECK(sbx_nav_write(n, &b) == 0);
    desk_shelve(V2_SBX_F_NAVDATA, "XXDB 2601", (const char *)b.p, b.len);
    CHECK(desk_navdata("XXDB 2601", closed) == 0);
    buf_free(&b);
    sbx_nav_drop(n);
    bn_wait(0.5);
}

static void world(int closed) { world_of(nav_world(), closed); }

static void pick(const char *callsign)
{
    const v2_sbx_aircraft *a = sbxc_by_callsign(sbw_box(bn_w), callsign);
    CHECK(a != NULL);
    if (a != NULL)
        ctl_select(tab(), a->session, 0);
    bn_frames(3);
}

/* The map's "All": the text is also a filter of the messages. */
static void fit_all(void)
{
    bn_text x;
    CHECK(bn_find(T(gui_sweatbox_map_fit_all), 1, 0, &x));
    bn_click(x.r.x + 5.0f, x.r.y + 5.0f);
    bn_wait(1.0);
}

static void look(const char *id, double nm)
{
    sbc_look(tab()->c, fix(id), nm);
    bn_wait(0.6);
}

static int sent_like(const char *pattern) { return bn_like(desk_last(), pattern); }

static void hover_text(const char *z)
{
    bn_text x;
    CHECK(bn_find(z, 1, 0, &x));
    bn_move(x.r.x + 5.0f, x.r.y + 5.0f);
    bn_frames(4);
}

/* A name in the panel at the right: it can be on the map too. */
static void press_leg(const char *z)
{
    bn_text x;
    int i;
    for (i = 0; bn_find(z, 1, i, &x) && x.r.x < 1060.0f; i++)
        ;
    CHECK(bn_find(z, 1, i, &x));
    bn_click(x.r.x + 5.0f, x.r.y + 5.0f);
    bn_frames(3);
}

/* A procedure in the panel; the list of legs has the same words farther down. */
static void press_part(const char *z)
{
    bn_text x;
    CHECK(bn_find(z, 1, 0, &x));
    bn_click(x.r.x + 5.0f, x.r.y + 5.0f);
    bn_frames(3);
}

/* An arrival: from the list of arrivals to the approach, each looked at before it is given. */
static void arrival(void)
{
    ctl_nav *n;
    const v2_sbx_fms *f;
    char cs[12];
    bn_open(1360, 800, 1.0f, "");
    session(1.0);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    world(0);
    n = tab()->nav;
    CHECK(n->from == NAV_SERVER && n->layers == 0);
    add("add i l j LUMIX 8000 A320");
    gw_copy(cs, sizeof cs, desk_ac[0].callsign);
    pick(cs);
    fit_all();
    away();
    CHECK(bn_says(T(gui_sweatbox_plan_none)) && !bn_sees("DB501")); /* nothing that was not asked for */
    clean("no-plan");
    CHECK(press(T(gui_sweatbox_plan_no_arrival)));
    bn_frames(3);
    CHECK(press("28L"));
    bn_frames(3);
    CHECK(bn_sees("LUMI2R") && bn_sees("ROSD1N") && !bn_sees(T(gui_sweatbox_plan_top))); /* that is for departures */
    hover_text("LUMI2R");
    CHECK(n->try_is == 1 && strcmp(n->try_line, "star lumi2r 28l") == 0 && bn_sees("DB501") && desk_sent() == 0);
    clean("look");
    CHECK(press("LUMI2R"));
    bn_frames(3);
    CHECK(press("LUMIX"));
    bn_wait(1.5);
    CHECK(sent_like("*: star lumi2r.lumix 28l"));
    away();
    f = sbxc_fms(sbw_box(bn_w), tab()->sel);
    CHECK(f != NULL && strcmp(f->star, "LUMI2R") == 0 && n->pick == PICK_NONE);
    CHECK(bn_says(T(gui_sweatbox_plan_on_plan)) && bn_sees("LUMI2R") && bn_sees("FL070"));
    clean("star");
    /* the approach that comes: it is only told; then it is cleared for it */
    CHECK(press(T(gui_sweatbox_plan_no_approach)));
    bn_frames(3);
    CHECK(bn_sees("RNAV Z 28L") && press("ILS 28L"));
    bn_frames(3);
    CHECK(bn_sees("GERPA") && bn_sees(T(gui_sweatbox_plan_vectors)));
    clean("approaches");
    CHECK(press("NOLDA"));
    bn_wait(1.5);
    CHECK(sent_like("*: expect i28l nolda") && desk_ac[0].app_cleared == 0);
    away();
    look("XDB", 62.0);
    clean("gap");
    bn_move(1200.0f, 500.0f);
    bn_wheel(-30.0f);
    bn_frames(3);
    CHECK(bn_says(T(gui_sweatbox_plan_gap))); /* GERPA to NOLDA: nobody said how */
    CHECK(bn_says(T(gui_sweatbox_plan_missed)));
    clean("legs");
    say("skip 600");
    bn_wait(1.0);
    away();
    tab()->side_y = 0;
    bn_frames(2);
    shot("later");
    /* a point of the plan in the list: what can be done there */
    press_leg("DB503");
    CHECK(bn_sees(T(gui_sweatbox_navigation_do_skip)) && n->leg_open > 0);
    clean("leg");
    bn_chord(GK_ESC, 0);
    bn_frames(3);
    CHECK(n->leg_open == 0);
    tab()->side_y = 0;
    /* off its plan: the way back is offered, and seen before it is given */
    CHECK(!bn_sees(T(gui_sweatbox_action_rejoin)));
    say("fh 150");
    away();
    CHECK(desk_ac[0].lnav == 0 && bn_says(T(gui_sweatbox_plan_on_heading)) && bn_sees(T(gui_sweatbox_action_rejoin)));
    clean("off");
    hover_text(T(gui_sweatbox_action_rejoin));
    CHECK(strcmp(n->try_line, "rejoin") == 0 && n->try_is == 1);
    clean("back");
    CHECK(press(T(gui_sweatbox_action_rejoin)));
    bn_wait(1.5);
    CHECK(sent_like("*: rejoin") && desk_ac[0].lnav == 1 && !bn_sees(T(gui_sweatbox_action_rejoin)));
    away();
}

/* Fixes on the map: the right button, a command that wants one, a drag; and nothing without one. */
/* It goes around: what it flies then is a flight like any other, once on the map and open in the list. */
static void around(void)
{
    const v2_sbx_fms *f;
    ctl_nav *n;
    size_t i, on = 0, later = 0;
    bn_open(1360, 800, 1.0f, "");
    session(1.0);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    world(0);
    n = tab()->nav;
    add("add i l j NOLDA 3000 A320");
    pick(desk_ac[0].callsign);
    say("app i28l nolda");
    bn_wait(1.0);
    f = sbxc_fms(sbw_box(bn_w), tab()->sel);
    CHECK(f != NULL && !n->now.around);
    for (i = 0; f != NULL && i < f->nleg; i++)
        later += f->leg[i].sec == 4 && n->now.end[i] >= 0.0;
    CHECK(later == 0); /* its line ends at the runway */
    clean("before-missed");
    say("missed");
    bn_wait(1.0);
    f = sbxc_fms(sbw_box(bn_w), tab()->sel);
    CHECK(f != NULL && n->now.around);
    for (i = later = 0; f != NULL && i < f->nleg; i++)
        if (f->leg[i].sec == 4 && sbn_named(&f->leg[i])) {
            later++;
            on += n->now.end[i] >= 0.0;
            CHECK(bn_count(f->leg[i].name) >= 1); /* in the list */
        }
    CHECK(later > 0 && on > 0);
    clean("missed");
    /* closed by hand it stays closed */
    CHECK(press(T(gui_sweatbox_plan_missed)));
    bn_wait(0.5);
    CHECK(n->missed_shut);
    clean("missed-closed");
    bn_close();
}

/* It cruises towards its top of descent: that is a ring on its line and a row in the list, and turns amber when it asks to go down. The
 * button for that is the first one, and what is told takes it off the list of those who wait. */
static void descends(void)
{
    const v2_sbx_aircraft *a;
    ctl_nav *n;
    sbv_xy was;
    int k;
    bn_open(1360, 800, 1.0f, "");
    session(1.0);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    world(0);
    n = tab()->nav;
    add("add i l j KUGAN 36000 B738");
    pick(desk_ac[0].callsign);
    say("star lumi2r.lumix 28l");
    say("dct lumix");
    say("skip 60");
    bn_wait(1.0);
    away();
    a = sbxc_aircraft(sbw_box(bn_w), tab()->sel);
    CHECK(a != NULL && a->tod_nm10 > 150 && a->waits == V2_SBX_WAITS_NO);
    CHECK(n->now.end[a->fms_leg] >= 0.0); /* the turn at LUMIX is sharp, and cuts the corner by miles */
    CHECK(!bn_sees(T(gui_sweatbox_action_descend)));
    sbc_look(tab()->c, fix("LUMIX"), 150.0);
    bn_wait(0.5);
    CHECK(n->top_fms != 0 && bn_count(T(gui_sweatbox_navigation_top_of_descent)) == 2); /* on the map, and in the list */
    clean("descent-ahead");
    /* it stays where it is while the aircraft comes nearer */
    was = n->top_at;
    for (k = 0; k < 4; k++) {
        say("skip 8");
        bn_wait(0.5);
        CHECK(n->top_fms != 0 && hypot(n->top_at.x - was.x, n->top_at.y - was.y) < 0.6 * SBV_FT_PER_NM);
    }
    for (k = 0; k < 20 && (a = sbxc_aircraft(sbw_box(bn_w), tab()->sel)) != NULL && a->waits != V2_SBX_WAITS_YOU; k++)
        say("skip 8");
    bn_wait(1.0);
    away();
    a = sbxc_aircraft(sbw_box(bn_w), tab()->sel);
    CHECK(a != NULL && a->waits == V2_SBX_WAITS_YOU && a->tod_nm10 > 0);
    CHECK(bn_says(a->status) && bn_sees(T(gui_sweatbox_action_descend)));
    clean("descent-due");
    /* past it, it has no place ahead any more, and still waits */
    say("skip 150");
    bn_wait(1.0);
    away();
    a = sbxc_aircraft(sbw_box(bn_w), tab()->sel);
    CHECK(a != NULL && a->waits == V2_SBX_WAITS_YOU && a->tod_nm10 < 0 && n->top_fms == 0);
    CHECK(bn_count(T(gui_sweatbox_navigation_top_of_descent)) == 0);
    clean("descent-past");
    say("dvia");
    bn_wait(1.0);
    a = sbxc_aircraft(sbw_box(bn_w), tab()->sel);
    CHECK(a != NULL && a->waits == V2_SBX_WAITS_NO && a->tod_nm10 == 0 && !sca_wants_down(a));
    bn_close();
}

/* On final it lands by itself: that is its plan too, and nothing asks to bring it back. Others near it keep their names. A hold is
 * a line of its own, round once, to the side that was said; and the first leg says how far it is. */
static void finals(void)
{
    static const char *const NAME[] = {"add i l j LUMIX 11000 A320", "add i l j LUMIX 11000 B738", "add i l j LUMIX 11000 A320"};
    const v2_sbx_fms *f;
    ctl_nav *n;
    size_t i;
    int k;
    bn_open(1360, 800, 1.0f, "");
    session(1.0);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    world(0);
    n = tab()->nav;
    add("add i l j NOLDA 3000 A320");
    pick(desk_ac[0].callsign);
    say("app i28l nolda");
    for (k = 0; k < 40 && desk_ac[0].st != SBX_ST_FINAL; k++)
        say("skip 15");
    away();
    CHECK(desk_ac[0].st == SBX_ST_FINAL && desk_ac[0].lnav == 0 && !desk_ac[0].on_ground);
    CHECK(bn_says(T(gui_sweatbox_plan_on_plan)) && !bn_says(T(gui_sweatbox_plan_on_heading)) && !bn_sees(T(gui_sweatbox_action_rejoin)));
    clean("final");
    say("fh 180"); /* and taken off it again */
    away();
    CHECK(bn_says(T(gui_sweatbox_plan_on_heading)) && bn_sees(T(gui_sweatbox_action_rejoin)));
    say("del");
    bn_wait(1.0);
    for (k = 0; k < 3; k++) {
        add(NAME[k]);
        say("skip 30");
    }
    pick(desk_ac[1].callsign);
    say("star lumi2r.lumix 28l");
    say("hfix db502 l");
    sbc_look(tab()->c, ctl_pose_of(tab(), tab()->sel)->at, 90.0);
    bn_wait(1.0);
    away();
    for (k = 0; k < 3; k++)
        CHECK(bn_count(desk_ac[k].callsign) >= (k == 1 ? 3 : 2)); /* in the list and on the map */
    f = sbxc_fms(sbw_box(bn_w), tab()->sel);
    for (i = 1; f != NULL && i < f->nleg && !(f->leg[i].flags & V2_SBX_L_HOLD); i++) {}
    CHECK(f != NULL && i < f->nleg && f->leg[i].turn == 'L' && sbn_hold_sign(n->set, &f->leg[i]) == SBN_SIGN_HOLD_LEFT);
    CHECK(f != NULL && i < f->nleg && n->now.end[i] > n->now.end[i - 1u] + 4.0);
    clean("trail");
    bn_close();
}

static void clicks(void)
{
    ctl_nav *n = tab()->nav;
    px a, b;
    int sent;
    CHECK(press(T(gui_sweatbox_navigation_layers)));
    bn_frames(3);
    CHECK(press(T(gui_sweatbox_navigation_layer_fixes)));
    CHECK(press(T(gui_sweatbox_navigation_layer_navaids)));
    CHECK(press(T(gui_sweatbox_navigation_layer_airways)));
    CHECK(press(T(gui_sweatbox_navigation_layer_procedures)));
    bn_frames(3);
    CHECK(n->layers == 15u && strcmp(sbw_conf(bn_w, "navdata.layers"), "15") == 0 && n->npt > 20u && bn_sees("CAV") + bn_sees("BRV") + bn_sees("XDB") > 0);
    clean("layers");
    CHECK(press(T(gui_sweatbox_navigation_layer_procedures)));
    bn_chord(GK_ESC, 0);
    bn_frames(3);
    CHECK(!n->layers_open);
    /* the menu of a fix */
    b = on_screen(fix("DB702"));
    bn_move(b.x, b.y);
    bn_frames(2);
    bn_press(1, 1);
    bn_frames(1);
    bn_press(1, 0);
    bn_frames(3);
    CHECK(n->menu && strcmp(n->menu_fix, "DB702") == 0);
    clean("menu");
    sent = desk_sent();
    bn_click(b.x + 5.0f, b.y - 60.0f); /* beside it: only shut */
    bn_frames(3);
    CHECK(!n->menu && desk_sent() == sent && tab()->sel != 0);
    bn_move(b.x, b.y);
    bn_frames(2);
    bn_press(1, 1);
    bn_frames(1);
    bn_press(1, 0);
    bn_frames(3);
    CHECK(press(T(gui_sweatbox_navigation_do_hold)));
    bn_wait(1.5);
    CHECK(sent_like("*: hfix db702") && !n->menu);
    away();
    tab()->side_y = 0;
    bn_frames(2);
    CHECK(bn_sees(T(gui_sweatbox_navigation_hold)));
    clean("hold");
    /* and in the same place it is taken back */
    b = on_screen(fix("DB702"));
    bn_move(b.x, b.y);
    bn_frames(2);
    bn_press(1, 1);
    bn_frames(1);
    bn_press(1, 0);
    bn_frames(3);
    CHECK(n->menu && bn_sees(T(gui_sweatbox_navigation_do_cancel_hold)) && !bn_sees(T(gui_sweatbox_navigation_do_hold)));
    clean("hold-menu");
    CHECK(press(T(gui_sweatbox_navigation_do_cancel_hold)));
    bn_wait(1.5);
    CHECK(sent_like("*: xhold") && !n->menu);
    away();
    tab()->side_y = 0;
    bn_frames(2);
    CHECK(sbxc_fms(sbw_box(bn_w), tab()->sel) != NULL && sbn_hold(sbxc_fms(sbw_box(bn_w), tab()->sel), 0, "", &sent) < 0);
    clean("no-hold");
    /* a button that wants a fix: a click puts it into the line, a second one sends it; the map alone does nothing */
    CHECK(press(bn_ask(T(gui_sweatbox_action_direct)))); shot("dbg-direct");
    bn_frames(3);
    CHECK(strcmp(tab()->line, "dct ") == 0 && ctl_nav_mode(tab()) == NAV_MODE_FIX && bn_says(T(gui_sweatbox_navigation_banner_fix)));
    sent = desk_sent();
    bn_click(500.0f, 500.0f);
    bn_frames(3);
    CHECK(desk_sent() == sent && strcmp(tab()->line, "dct ") == 0 && tab()->sel != 0);
    b = on_screen(fix("DB442"));
    bn_move(b.x, b.y);
    bn_frames(3);
    CHECK(strcmp(n->on, "DB442") == 0 && n->try_is == 1 && strcmp(n->try_line, "dct db442 ") == 0);
    shot("direct"); /* the note is over the names there */
    bn_click(b.x, b.y);
    bn_wait(1.0);
    CHECK(desk_sent() == sent && strcmp(tab()->line, "dct db442 ") == 0);
    bn_key(NK_KEY_ENTER);
    bn_wait(1.5);
    CHECK(sent_like("*: dct db442") && desk_sent() == sent + 1);
    /* the aircraft is dragged: to nothing, and to a fix */
    a = on_screen(ctl_pose_of(tab(), tab()->sel)->at);
    b = on_screen(fix("DB402"));
    bn_drag(a.x, a.y, b.x + 30.0f, b.y - 40.0f);
    bn_wait(0.5);
    CHECK(desk_sent() == sent + 1 && !n->drag);
    a = on_screen(ctl_pose_of(tab(), tab()->sel)->at);
    bn_move(a.x, a.y);
    bn_press(0, 1);
    bn_frames(2);
    bn_move(a.x + 70.0f, a.y - 60.0f); /* where there is nothing */
    bn_frames(2);
    CHECK(n->drag && bn_says(T(gui_sweatbox_navigation_drag)));
    bn_move(b.x + 2.0f, b.y);
    bn_frames(2);
    CHECK(n->try_is == 1 && strcmp(n->try_line, "dct db402") == 0);
    CHECK(bn_says(bn_fill(T(gui_sweatbox_navigation_drag_on), "DB402")) && bn_cut_text() == 0);
    shot("drag");
    bn_press(0, 0);
    bn_wait(1.5);
    CHECK(sent_like("*: dct db402") && desk_sent() == sent + 2);
    /* names complete the line: first those of its plan */
    ctl_write(tab(), "dct ");
    bn_type("db7"); /* one of them is ahead, others are not in it */
    bn_frames(3);
    CHECK(tab()->hint.n >= 2u && strncmp(tab()->hint.v[0].text, "db702", 5) == 0);
    clean("complete");
    ctl_write(tab(), "");
    bn_frames(2);
    /* only there: nothing of the plan comes after it, and it is not lost */
    b = on_screen(fix("DB442"));
    bn_move(b.x, b.y);
    bn_frames(2);
    bn_press(1, 1);
    bn_frames(1);
    bn_press(1, 0);
    bn_frames(3);
    clean("menu-plan");
    CHECK(press(T(gui_sweatbox_navigation_do_direct_only)));
    bn_wait(1.5);
    CHECK(sent_like("*: dct db442 only"));
    away();
    clean("only");
    {
        const v2_sbx_fms *f = sbxc_fms(sbw_box(bn_w), tab()->sel);
        size_t i, end = f != NULL ? sbn_over(f) : 0;
        CHECK(f != NULL && end > 0 && end < f->nleg && strcmp(f->leg[end - 1u].name, "DB442") == 0 && (f->leg[end - 1u].flags & V2_SBX_L_ACTIVE));
        CHECK(n->now.over == end && bn_says(T(gui_sweatbox_plan_over)) && !bn_says(T(gui_sweatbox_plan_gap)));
        for (i = 0; f != NULL && i < f->nleg; i++) /* the map has only what it will do */
            CHECK(i < end || n->now.end[i] < 0.0);
        CHECK(bn_says(T(gui_sweatbox_action_rejoin))); /* and that is the way back to the rest */
    }
}

/* What a name did while the aircraft glided: where it is beside its place, and when it was last somewhere else. */
typedef struct {
    uint64_t key;
    float x, y, h, old_x, old_y, old_h;
    int seen, changed, old_seen;
} glided;
static glided glide_tag[400];
static size_t nglide;
static int glide_frame, glide_moves, glide_flips;
static float glide_dx, glide_dy; /* how far the map went since the first frame */

static void a_glide(void *ud, uint64_t key, struct nk_rect r, int boxed)
{
    glided *g = NULL;
    size_t i;
    (void)ud;
    if (boxed)
        return; /* the aircraft's own */
    for (i = 0; i < nglide && g == NULL; i++)
        if (glide_tag[i].key == key)
            g = &glide_tag[i];
    if (g == NULL) {
        if (nglide == sizeof glide_tag / sizeof glide_tag[0])
            return;
        g = &glide_tag[nglide++];
        memset(g, 0, sizeof *g);
        g->key = key;
        g->changed = -1000;
        g->old_seen = -1;
        g->seen = glide_frame;
        g->x = r.x - glide_dx, g->y = r.y - glide_dy, g->h = r.h;
        return;
    }
    r.x -= glide_dx;
    r.y -= glide_dy;
    if (g->seen < glide_frame - 1) { /* it was gone */
        glide_moves++;
        glide_flips += glide_frame - g->seen < 120;
        g->changed = glide_frame;
    } else if (fabsf(r.x - g->x) > 3.0f || fabsf(r.y - g->y) > 3.0f || fabsf(r.h - g->h) > 1.0f) {
        glide_moves++;
        glide_flips += glide_frame - g->changed < 120;
        g->changed = glide_frame;
    }
    g->x = r.x, g->y = r.y, g->h = r.h;
    g->seen = glide_frame;
}

/* So many seconds of flight at 60 frames a second: names stay where they are, or give way once. */
static void glide(const char *what, double nm, int follow, double seconds)
{
    const ctl *t = tab();
    static const sbv_xy zero;
    double x0, y0, x, y;
    sbx_pt from = ctl_pose_of(t, t->sel)->at, to;
    if (follow)
        sbc_look(t->c, from, nm);
    bn_frames(1);
    sbv_screen(sbc_view(t->c), zero, &x0, &y0);
    nglide = 0;
    glide_moves = glide_flips = 0;
    for (glide_frame = 0; glide_frame < (int)(seconds * 60.0); glide_frame++) {
        if (follow) /* the map moves with it */
            sbc_look(t->c, ctl_pose_of(t, t->sel)->at, nm);
        bn_frames(1);
        sbv_screen(sbc_view(t->c), zero, &x, &y);
        glide_dx = (float)(x - x0);
        glide_dy = (float)(y - y0);
        sbc_each_tag(t->c, a_glide, NULL);
    }
    printf("glide, %s: %d names, %d changes, %d of them back and forth\n", what, (int)nglide, glide_moves, glide_flips);
    CHECK(nglide > 1u && glide_flips == 0);
    to = ctl_pose_of(t, t->sel)->at;
    CHECK(gm_dist_nm(from.lat, from.lon, to.lat, to.lon) > 1.5); /* it did fly, */
    CHECK((hypot((double)glide_dx, (double)glide_dy) > 20.0) == (follow != 0)); /* and the map with it */
}

static void gliding(void)
{
    static const struct {
        const char *what;
        double nm;
        unsigned layers;
        int follow;
    } G[] = {{"still", 70.0, 0, 0}, {"still, with layers", 70.0, 15u, 0}, {"followed", 60.0, 0, 1}, {"followed, with layers", 60.0, 15u, 1}};
    size_t i;
    bn_open(1360, 800, 1.0f, "");
    session(1.0);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    world(0);
    add("add i l j LUMIX 8000 A320");
    pick(desk_ac[0].callsign);
    say("star lumi2r 28l");
    say("expect i28l nolda");
    bn_wait(1.0);
    for (i = 0; i < sizeof G / sizeof G[0]; i++) {
        tab()->nav->layers = G[i].layers;
        sbc_look(tab()->c, G[i].follow ? ctl_pose_of(tab(), tab()->sel)->at : fix("DB501"), G[i].nm);
        bn_wait(1.0);
        glide(G[i].what, G[i].nm, G[i].follow, 45.0);
    }
    bn_close();
}

/* The field for the top altitude, at the right of its label; the click selects what is in it. */
static void in_top_field(const char *type)
{
    bn_text x;
    int i;
    CHECK(bn_find(T(gui_sweatbox_plan_top), 1, 0, &x));
    bn_click(x.r.x + 160.0f, x.r.y + 5.0f);
    bn_frames(3);
    CHECK(sbw_focused(bn_w) == EDIT_TOP);
    if (type[0] != '\0')
        bn_type(type);
    else
        for (i = 0; i < 8; i++)
            bn_key(NK_KEY_BACKSPACE);
    bn_frames(2);
    bn_key(NK_KEY_ENTER);
    bn_wait(1.5);
}

/* How high aircraft climb on the departure, in the list of departures: what counts and why, and Enter sets it for all on it. */
static void top_altitude(void)
{
    const v2_sbx_aircraft *a = ctl_sel(tab());
    ctl_nav *n = tab()->nav;
    char was[12];
    int sent0, by = a->sid_top_by;
    uint32_t ft = a->sid_top;
    CHECK(a->on_ground && ft > 0 && (by == V2_SBX_TOP_PATH || by == V2_SBX_TOP_AIRPORT));
    CHECK(!bn_sees(T(gui_sweatbox_plan_top))); /* only while a departure is chosen */
    press_part(bn_fill(T(gui_sweatbox_plan_sid_to), "LUMI1A", "LUMIX"));
    CHECK(n->pick == PICK_SID && bn_sees(T(gui_sweatbox_plan_top)));
    snprintf(was, sizeof was, "%u", (unsigned)ft);
    CHECK(strcmp(n->top, was) == 0 && bn_sees(by == V2_SBX_TOP_PATH ? T(gui_sweatbox_plan_top_path) : T(gui_sweatbox_plan_top_airport)));
    away();
    clean("top-first");
    in_top_field("9000");
    a = ctl_sel(tab());
    CHECK(sent_like("topalt lumi 9000") && a->sid_top == 9000u && a->sid_top_by == V2_SBX_TOP_SET);
    CHECK(n->pick == PICK_SID && strcmp(n->top, "9000") == 0 && bn_sees(T(gui_sweatbox_plan_top_set)) && sbw_focused(bn_w) != EDIT_TOP);
    away();
    clean("top-set");
    sent0 = desk_sent();
    in_top_field("9000"); /* that is what it is */
    CHECK(desk_sent() == sent0);
    in_top_field("high");
    CHECK(desk_sent() == sent0 && bn_says(T(gui_sweatbox_aircraft_bad_altitude)));
    bn_chord(GK_ESC, 0);
    bn_wait(0.5);
    if (n->pick != PICK_SID)
        press_part(bn_fill(T(gui_sweatbox_plan_sid_to), "LUMI1A", "LUMIX"));
    CHECK(strcmp(n->top, "9000") == 0); /* what was wrong is gone with the field */
    in_top_field("");
    a = ctl_sel(tab());
    CHECK(sent_like("topalt lumi off") && a->sid_top == ft && a->sid_top_by == by && strcmp(n->top, was) == 0);
    press_part(bn_fill(T(gui_sweatbox_plan_sid_to), "LUMI1A", "LUMIX"));
    CHECK(n->pick == PICK_NONE);
}

/* On the ground: a departure and its line, before it moves; and in a session whose data is somebody else's. */
static void departure(void)
{
    ctl_nav *n = tab()->nav;
    const v2_sbx_fms *f;
    add("add i l j @S1 A320");
    pick(desk_ac[1].callsign);
    CHECK(bn_sees(T(gui_sweatbox_plan_no_approach)) && !bn_sees(T(gui_sweatbox_plan_no_arrival))); /* it goes nowhere yet: see planned */
    f = sbxc_fms(sbw_box(bn_w), tab()->sel); /* it filed one */
    CHECK(f != NULL);
    press_part(f != NULL && f->sid[0] != '\0' ? bn_fill(T(gui_sweatbox_plan_sid_to), f->sid, f->sid_trans) : T(gui_sweatbox_plan_no_departure));
    bn_frames(3);
    CHECK(press("28R"));
    bn_frames(2);
    CHECK(press("LUMI1A"));
    bn_frames(3);
    CHECK(press("LUMIX"));
    bn_wait(1.5);
    CHECK(sent_like("*: sid lumi1a.lumix 28r"));
    away();
    clean("sid");
    top_altitude();
    CHECK(desk_navdata("XXDB 2601", 1) == 0);
    bn_wait(1.0);
    CHECK(n->from == NAV_NOWHERE && n->set == NULL && sbxc_nav(sbw_box(bn_w)) == SBXC_NAVDATA_PRIVATE);
    CHECK(bn_sees(bn_fill(T(gui_sweatbox_plan_sid_to), "LUMI1A", "LUMIX")) && bn_sees("DB402")); /* its plan is there all the same */
    press_part(bn_fill(T(gui_sweatbox_plan_sid_to), "LUMI1A", "LUMIX"));
    bn_frames(3);
    CHECK(strcmp(tab()->line, "sid ") == 0 && n->pick == PICK_NONE); /* names to choose from are not */
    clean("closed");
    ctl_write(tab(), "");
    tab()->desk = DESK_NAVDATA;
    bn_frames(3);
    CHECK(bn_says(T(gui_sweatbox_navdata_private_other)) && bn_says(bn_fill(T(gui_sweatbox_navdata_session_private), "XXDB")));
    clean("closed-page");
    bn_close();
}

/* Before the departure: the arrival and the approach at the destination, chosen as in the air. */
static void planned(int w, int h, float scale)
{
    ctl_nav *n;
    const v2_sbx_fms *f;
    const char *cs;
    char name[40];
    bn_text x;
    int sent0;
    bn_open(w, h, scale, "");
    session(1.0);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    world_of(nav_world_twin(), 0); /* XXDC has all that XXDB has */
    n = tab()->nav;
    add("add i l j @S1 A320");
    cs = desk_ac[0].callsign;
    pick(cs);
    away();
    /* without a destination: the button is there, and says what is missing */
    sent0 = desk_sent();
    press_part(T(gui_sweatbox_plan_no_approach));
    CHECK(n->pick == PICK_NONE && desk_sent() == sent0 && bn_says(T(gui_sweatbox_off_destination)));
    away();
    snprintf(name, sizeof name, "planned-%d-nowhere", w);
    clean(name);
    /* one that nobody knows how to land at */
    say("fp a320 160 xxdb lumi1a lumix cav xxfa");
    away();
    sent0 = desk_sent();
    CHECK(!bn_sees(T(gui_sweatbox_plan_no_arrival)));
    snprintf(name, sizeof name, "planned-%d-unknown", w);
    clean(name);
    press_part(T(gui_sweatbox_plan_no_approach));
    CHECK(n->pick == PICK_NONE && desk_sent() == sent0 && bn_says(T(gui_sweatbox_off_approaches)));
    /* the way there is found by itself, until somebody chooses another one */
    say("fp a320 160 xxdb lumi1a lumix cav xxdc");
    away();
    f = sbxc_fms(sbw_box(bn_w), tab()->sel);
    CHECK(f != NULL && strcmp(f->arr, "XXDC") == 0 && strcmp(f->app, "I10L") == 0 && f->star[0] == '\0');
    CHECK(bn_sees(T(gui_sweatbox_plan_no_arrival)) && !bn_sees(T(gui_sweatbox_plan_no_approach)));
    snprintf(name, sizeof name, "planned-%d", w);
    clean(name);
    n->pick_clear = 1; /* as it was left for one in the air */
    press_part(bn_find("ILS 10L", 1, 0, &x) ? "ILS 10L" : bn_fill(T(gui_sweatbox_plan_approach_via), "ILS 10L", f->app_trans));
    CHECK(n->pick == PICK_APPROACH && strcmp(n->pick_apt, "XXDC") == 0 && strcmp(n->pick_rwy, "10L") == 0);
    CHECK(!bn_sees(T(gui_sweatbox_plan_clear)) && !bn_sees(T(gui_sweatbox_plan_expect))); /* nobody is cleared for it on the ground */
    CHECK(press("10R"));
    bn_frames(3);
    hover_text("ILS 10R");
    CHECK(n->try_is == 1 && strcmp(n->try_line, "expect i10r") == 0);
    CHECK(press("ILS 10R"));
    bn_frames(3);
    away();
    CHECK(bn_sees(T(gui_sweatbox_plan_any_way)) && bn_sees("DORUN") && !bn_sees(T(gui_sweatbox_plan_vectors)));
    snprintf(name, sizeof name, "planned-%d-list", w);
    clean(name);
    CHECK(press(T(gui_sweatbox_plan_any_way)));
    bn_wait(1.5);
    CHECK(sent_like("*: expect i10r") && n->pick == PICK_NONE);
    f = sbxc_fms(sbw_box(bn_w), tab()->sel);
    CHECK(f != NULL && strcmp(f->app, "I10R") == 0 && strcmp(f->sid, "LUMI1A") == 0);
    /* the arrival after it: for that runway, and the approach stays */
    away();
    press_part(T(gui_sweatbox_plan_no_arrival));
    CHECK(n->pick == PICK_STAR && strcmp(n->pick_apt, "XXDC") == 0 && strcmp(n->pick_rwy, "10R") == 0);
    CHECK(press("LUMI2R"));
    bn_frames(3);
    CHECK(press("LUMIX"));
    bn_wait(1.5);
    CHECK(sent_like("*: star lumi2r.lumix 10r"));
    f = sbxc_fms(sbw_box(bn_w), tab()->sel);
    CHECK(f != NULL && strcmp(f->star, "LUMI2R") == 0 && strcmp(f->app, "I10R") == 0 && strcmp(f->sid, "LUMI1A") == 0);
    away();
    snprintf(name, sizeof name, "planned-%d-done", w);
    clean(name);
    bn_close();
}

static void twice_at(px p)
{
    bn_move(p.x, p.y);
    bn_frames(3);
    bn_click(p.x, p.y);
    bn_frames(4);
    bn_click(p.x, p.y);
    bn_wait(1.5);
}

/* Clicks that are not meant: the second one of a double click, on what the first one put there; and one on the map, for a line that
 * the map did not write. And what is said when there are no fixes to be clicked. */
static void unmeant(void)
{
    ctl_nav *n;
    bn_text x;
    px at;
    int sent, i;
    char miles[16];
    bn_open(1360, 800, 1.0f, "");
    session(1.0);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    world(0);
    add("add i l j LUMIX 11000 A320");
    pick(desk_ac[0].callsign);
    n = tab()->nav;
    say("star lumi2r.lumix 28l");
    for (i = 0; i < 12; i++) { /* wherever the button is: with more or fewer above it, and with the speed in its words */
        char z[80];
        gw_copy(tab()->spd, sizeof tab()->spd, i & 1 ? "210" : "");
        n->missed_shut = 0;
        n->pick = PICK_APPROACH;
        n->pick_clear = 1;
        n->pick_open = 1; /* the first in the list */
        gw_copy(n->pick_apt, sizeof n->pick_apt, "XXDB");
        gw_copy(n->pick_rwy, sizeof n->pick_rwy, i & 2 ? "28R" : "28L");
        away();
        snprintf(z, sizeof z, "%s", bn_fill(T(gui_sweatbox_action_cleared_with), bn_fill(T(gui_sweatbox_action_say_s), "210"), i & 2 ? "ILS 28R" : "ILS 28L"));
        CHECK(bn_find(i & 1 ? z : T(gui_sweatbox_plan_vectors), 1, 0, &x));
        at.x = x.r.x + 3.0f + 10.0f * (float)(i / 4);
        at.y = x.r.y + 4.0f;
        sent = desk_sent();
        twice_at(at);
        CHECK(desk_sent() == sent + 1 + (i & 1) && tab()->spd[0] == '\0' && strstr(desk_line(sent), i & 2 ? ": app i28r vectors" : ": app i28l vectors") != NULL);
        CHECK(!(i & 1) || sent_like("*: spd 210"));
    }
    /* a double click on a fix sends the line that the first click made; not one that was typed afterwards */
    tab()->spd[0] = '\0'; /* it would be said together with this */
    away();
    fit_all();
    CHECK(press(bn_ask(T(gui_sweatbox_action_direct))));
    bn_frames(3);
    sent = desk_sent();
    twice_at(on_screen(fix("DB503")));
    CHECK(desk_sent() == sent + 1 && sent_like("*: dct db503*"));
    ctl_write(tab(), "");
    bn_type("fh 120");
    bn_wait(1.0);
    twice_at(on_screen(fix("DB442")));
    CHECK(desk_sent() == sent + 1 && strcmp(tab()->line, "fh 120") == 0);
    ctl_write(tab(), "dct ");
    bn_frames(3);
    at = on_screen(fix("DB503"));
    bn_click(at.x, at.y);
    bn_wait(1.0);
    ctl_write(tab(), "fh 120");
    bn_wait(0.5);
    twice_at(at);
    CHECK(desk_sent() == sent + 1 && strcmp(tab()->line, "fh 120") == 0);
    ctl_write(tab(), "");
    /* on its way to the first point of its plan: so far it is from there, not from nowhere */
    add("add i l j -300 60 11000 A320");
    n->pick_clear = 1;
    pick(desk_ac[1].callsign);
    CHECK(!n->pick_clear); /* "Clear for it" was chosen for the one before: a click for this one only says what to expect */
    say("star lumi2r.lumix 28l");
    bn_wait(1.5);
    CHECK(ctl_sel(tab()) != NULL && ctl_sel(tab())->next_nm10 > 100);
    snprintf(miles, sizeof miles, "%.0f", ctl_sel(tab()) != NULL ? ctl_sel(tab())->next_nm10 / 10.0 : 0.0);
    CHECK(bn_count(miles) >= 1 && bn_count("0.0") == 0);
    clean("miles");
    pick(desk_ac[0].callsign);
    /* somebody else's data: the names of its plan can be clicked, others typed; the switches say why they are not there, and lead on */
    CHECK(desk_navdata("XXDB 2601", 1) == 0);
    bn_wait(1.0);
    CHECK(n->set == NULL);
    ctl_write(tab(), "dct ");
    away();
    CHECK(bn_says(T(gui_sweatbox_navigation_banner_planned)));
    clean("banner-planned");
    ctl_write(tab(), "");
    n->layers_open = 1;
    bn_frames(3);
    CHECK(bn_says(T(gui_sweatbox_navdata_private_other)));
    clean("layers-private");
    CHECK(press(bn_ask(T(gui_sweatbox_navdata_offer_page))));
    bn_frames(3);
    CHECK(tab()->desk == DESK_NAVDATA && !n->layers_open);
    bn_chord(GK_ESC, 0);
    bn_wait(0.5);
    add("add i l j -90 20 8000 A320"); /* without a plan */
    pick(desk_ac[2].callsign);
    ctl_write(tab(), "dct ");
    away();
    CHECK(bn_says(T(gui_sweatbox_navigation_banner_type)) && bn_says(T(gui_sweatbox_navigation_banner_type_why)));
    clean("banner-type");
    CHECK(desk_navdata("", 0) == 0);
    bn_wait(1.0);
    CHECK(bn_says(T(gui_sweatbox_navigation_banner_none)) && bn_says(T(gui_sweatbox_navigation_banner_none_why)));
    clean("banner-none");
    bn_close();
}

/* Small windows, and large letters. */
static void sizes(void)
{
    static const struct { int w, h; float scale; } S[] = {{1024, 640, 1.0f}, {900, 600, 1.25f}, {1700, 1000, 2.0f}, {900, 560, 1.0f}};
    size_t i;
    for (i = 0; i < sizeof S / sizeof S[0]; i++) {
        char name[40];
        bn_text x;
        bn_open(S[i].w, S[i].h, S[i].scale, "");
        session(1.0);
        bn_net(SBW_ONLINE, NULL);
        bn_wait(1.0);
        world(0);
        add("add i l j TEVKA 9000 A320");
        pick(desk_ac[0].callsign);
            tab()->nav->layers = 15u;
        say("star lumi2r.tevka 10l");
        say("app i10l");
        look("XDB", 80.0);
        away();
        snprintf(name, sizeof name, "size-%d", S[i].w);
        clean(name);
        tab()->side_y = 0;
        bn_frames(3);
        CHECK(bn_find(bn_fill(T(gui_sweatbox_plan_approach_via), "ILS 10L", "DORUN"), 1, 0, &x));
        bn_click(x.r.x + 5.0f, x.r.y + 5.0f);
        bn_frames(3);
        CHECK(tab()->nav->pick == PICK_APPROACH); /* with the button that people press */
        away();
        CHECK(bn_sees("28R") && bn_sees("ILS 10L")); /* there is room for the list, however low the window is */
        snprintf(name, sizeof name, "size-%d-list", S[i].w);
        clean(name);
        CHECK(press(T(gui_sweatbox_navigation_layers)));
        away();
        CHECK(tab()->nav->layers_open && bn_sees(bn_fill(T(gui_sweatbox_navdata_cycle), tab()->nav->about.cycle)));
        snprintf(name, sizeof name, "size-%d-open", S[i].w);
        clean(name);
        tab()->desk = DESK_NAVDATA;
        bn_frames(3);
        snprintf(name, sizeof name, "size-%d-page", S[i].w);
        clean(name);
        bn_close();
    }
}

/* The manual's pictures of navigation, all of the invented airport: what is written there is what is done here. */
static void picture_of(const char *name)
{
    char z[600];
    CHECK(bn_cut_text() == 0 && bn_crossed() == 0);
    tidy(name);
    snprintf(z, sizeof z, "%s/%s.png", shots, name);
    CHECK(bn_shot(z) == 0);
}

static void for_the_manual(void)
{
    px a, b;
    bn_open(1360, 800, 1.0f, "");
    session(1.0);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    world(0);
    /* an arrival on its way: LUMI2R, with the ILS to come */
    add("add i l j LUMIX 11000 A320");
    pick(desk_ac[0].callsign);
    bn_frames(3);
    say("star lumi2r.lumix 28l");
    say("skip 420");
    sbc_look(tab()->c, fix("DB503"), 62.0);
    bn_wait(1.0);
    /* the approach is chosen: only what it adds is blue */
    press_part(T(gui_sweatbox_plan_no_approach));
    hover_text("ILS 28L");
    bn_wait(0.5);
    picture_of("approach");
    away();
    bn_chord(GK_ESC, 0);
    say("expect i28l nolda");
    bn_wait(1.0);
    away();
    picture_of("flightplan");
    /* direct to a fix, by dragging */
    tab()->nav->layers = 1u;
    bn_wait(0.5);
    {
        double x, y;
        sbv_screen(sbc_view(tab()->c), sbc_xy(tab()->c, ctl_pose_of(tab(), tab()->sel)->at), &x, &y);
        a.x = (float)x, a.y = (float)y;
    }
    b = on_screen(fix("DB503"));
    bn_move(a.x, a.y);
    bn_press(0, 1);
    bn_frames(2);
    bn_move((a.x + b.x) / 2.0f, (a.y + b.y) / 2.0f + 30.0f);
    bn_frames(2);
    bn_move(b.x + 2.0f, b.y);
    bn_frames(3);
    picture_of("direct");
    bn_press(0, 0);
    bn_close();
    /* three on their way to the airport, before they are added */
    bn_open(1360, 800, 1.0f, "");
    session(1.0);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    world(0);
    press(T(gui_sweatbox_control_add));
    press(T(gui_sweatbox_add_on_route));
    bn_type("SOKRA UX14 LUMIX LUMI2R XXDB");
    tab()->add.count = 3;
    tab()->add.gap = 10.0;
    bn_wait(1.5);
    CHECK(tab()->nav->along.shows && tab()->nav->along.adds.n == 3);
    picture_of("onroute");
    bn_close();
}

/* A folder of its own for the settings and what is kept: gone afterwards. */
static void at_home(void (*what)(void))
{
    const char *tmp = getenv("TMPDIR");
    char was[600], dir[600];
    snprintf(was, sizeof was, "%s", getenv("HOME"));
    snprintf(dir, sizeof dir, "%s/sbxui-fms-%ld", tmp != NULL && tmp[0] ? tmp : "/tmp", (long)getpid());
    (void)plat_remove_tree(dir);
    CHECK(plat_mkdir(dir) == 0 && setenv("HOME", dir, 1) == 0);
    CHECK(nav_world_apt(&apt) == 0);
    what();
    sbx_apt_free(&apt);
    (void)plat_remove_tree(dir);
    CHECK(setenv("HOME", was, 1) == 0);
}

void navigation_pictures(const char *to)
{
    shots = to;
    at_home(for_the_manual);
}

static void the_page(void)
{
    pages();
    before_a_session();
    states(1360, 1000, 1.0f);
    states(900, 700, 1.0f);
    states(1700, 1100, 1.5f);
    choosing(1360, 1000, 1.0f);
    choosing(900, 560, 1.0f);
}

void navigation_page(const char *to)
{
    shots = to;
    at_home(the_page);
}

static void all_of_it(void)
{
    arrival(); /* these three in one window */
    clicks();
    departure();
    planned(1360, 800, 1.0f);
    planned(900, 600, 1.0f);
    planned(1700, 1000, 2.0f);
    around();
    finals();
    descends();
    unmeant();
    gliding();
    sizes();
}

void navigation_plans(const char *to)
{
    shots = to;
    at_home(all_of_it);
}
