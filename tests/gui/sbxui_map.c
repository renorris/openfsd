/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The map of the Control tab, at a real airport and at the invented one (tests/unit/nav_world.h), with few aircraft and
 * with many, from far and from near: what is written on it and where, what a click there does, and what a frame of it
 * costs. SBXUI_ONLY=map runs this alone. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "bench.h"
#include "desk.h"
#include "gui/input.h"
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"
#include "sbxui.h"
#include "sweatbox/cmd.h"
#include "sweatbox/native.h"
#include "sweatbox/text.h"
#include "text/gui.h"
#include "../unit/nav_world.h"

#define FILES "docs/examples/sweatbox/"

static const char *shots;
static sbx_apt eidw, xxdb;

static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

/* ---- scenes ------------------------------------------------------------------------------ */

static int whole_file(const char *path, buf *b)
{
    char t[4096];
    size_t n;
    FILE *f = fopen(path, "rb");
    buf_init(b, SBX_FILE_MAX);
    while (f != NULL && (n = fread(t, 1, sizeof t, f)) > 0)
        buf_put(b, t, n);
    if (f != NULL)
        fclose(f);
    return f != NULL;
}

static void hear(void *ctx, const char *line) { gw_copy(ctx, 400, line); }

/* A command given to the simulation, not by the window. */
static void sim(const char *cs, const char *line)
{
    char last[400] = "";
    const v2_sbx_aircraft *a = cs != NULL ? desk_find(cs) : NULL;
    if ((cs != NULL && a == NULL) || sbx_sim_command(desk_sim(), a != NULL ? (uint32_t)(a->session - 1000u) : 0, line, hear, last) != 0)
        printf("sim %s: %s: %s\n", cs != NULL ? cs : "", line, last);
    bn_wait(1.1);
}

static void skip(int s)
{
    char z[40];
    snprintf(z, sizeof z, "skip %d", s);
    sim(NULL, z);
    sbx_sim_set_paused(desk_sim(), 0);
}

static void at_airport(const sbx_apt *a, int w, int h)
{
    char err[200] = "";
    v2_sbx_session *s;
    bn_open(w, h, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(0);
    bn_frames(8);
    desk_fly(1.0);
    CHECK(sbx_sim_set_airport(desk_sim(), a, err, sizeof err) == 0);
    s = &desk_session[0];
    gw_copy(s->icao, sizeof s->icao, a->icao);
    gw_copy(s->airport, sizeof s->airport, a->icao);
    gw_copy(s->name, sizeof s->name, "Evening");
    desk_airport(a);
    bn_wait(1.0);
    sbc_fit_airport(tab()->c);
    bn_wait(0.5);
}

static void pick(const char *cs)
{
    const v2_sbx_aircraft *a = sbxc_by_callsign(sbw_box(bn_w), cs);
    CHECK(a != NULL);
    ctl_select(tab(), a != NULL ? a->session : 0, 0);
    bn_wait(0.6);
}

static void nobody(void)
{
    ctl_select(tab(), 0, 0);
    bn_move(285.0f, 1.0f);
    bn_wait(0.3);
}

/* The mouse is on nothing of the map; who is selected stays so. */
static void nobody_near(void)
{
    bn_move(285.0f, 1.0f);
    bn_wait(0.3);
}

static const v2_sbx_aircraft *in_state(int st)
{
    int i;
    for (i = 0; i < desk_nac; i++)
        if (desk_ac[i].st == st)
            return &desk_ac[i];
    printf("no aircraft in state %d\n", st);
    return &desk_ac[0];
}

/* An evening: some at their stands, some that taxi or are pushed, some that land, some in the circuit. */
static void evening(int departures, int arrivals, int circuit)
{
    char z[60];
    int i, n = 0;
    snprintf(z, sizeof z, "departures %d", departures);
    sim(NULL, z);
    snprintf(z, sizeof z, "arrivals 28r %d 4", arrivals);
    sim(NULL, z);
    for (i = 0; i < circuit; i++) {
        snprintf(z, sizeof z, "add v s p -%d %d 1500 c172", 150 + i * 32, 5 + i);
        sim(NULL, z);
    }
    for (i = 0; i < desk_nac && n < departures / 2; i++)
        if (desk_ac[i].st == SBX_ST_PARKED) {
            sim(desk_ac[i].callsign, n % 3 == 1 ? "taxi 28l" : "push");
            n++;
        }
    skip(150);
    for (i = 0; i < desk_nac; i++)
        if (desk_ac[i].st == SBX_ST_HOLD && desk_ac[i].on_ground) {
            sim(desk_ac[i].callsign, "taxi 28l");
            break;
        }
    skip(60);
    bn_wait(1.0);
}

/* The middle of what a taxiway is, from its first point on (how: 0..1). */
static sbx_pt along(const sbx_apt *a, const char *name, double how)
{
    int i = sbx_apt_find(a, SBX_TAXIWAY, name, NULL);
    const sbx_surface *s;
    double all = 0, at = 0;
    size_t k;
    CHECK(i >= 0);
    if (i < 0)
        return a->s[0].pt[0];
    s = &a->s[i];
    for (k = 1; k < s->npt; k++)
        all += sbx_dist_ft(s->pt[k - 1u], s->pt[k]);
    for (k = 1; k < s->npt; k++) {
        double d = sbx_dist_ft(s->pt[k - 1u], s->pt[k]);
        if (at + d >= all * how)
            return sbx_offset(s->pt[k - 1u], sbx_bearing(s->pt[k - 1u], s->pt[k]), (all * how - at) / 6076.12);
        at += d;
    }
    return s->pt[s->npt - 1u];
}

/* ---- what is on the map ------------------------------------------------------------------ */

typedef struct { int n, letters; } words;

static void a_word(void *ud, float x, float y, float w, float h, const char *z, struct nk_color col)
{
    words *k = ud;
    const sbv_view *v = sbc_view(tab()->c);
    (void)w;
    (void)h;
    (void)col;
    if (x < v->x || x > v->x + v->w || y < v->y || y > v->y + v->h)
        return;
    k->n++;
    k->letters += (int)strlen(z);
}

/* Every name and label as it is drawn. */
typedef struct {
    struct nk_rect r;
    uint64_t key;
} label;
static label on_map[1200];
static int nlabel;

static void a_label(void *ud, uint64_t key, struct nk_rect r, int boxed)
{
    (void)ud;
    (void)boxed;
    if (nlabel < 1200) {
        on_map[nlabel].key = key;
        on_map[nlabel++].r = r;
    }
}

static void look_at_labels(void)
{
    nlabel = 0;
    sbc_each_tag(tab()->c, a_label, NULL);
}

static const label *label_of(uint64_t ac)
{
    int i;
    for (i = 0; i < nlabel; i++)
        if (on_map[i].key == (ac & ((1ull << 47) - 1u)))
            return &on_map[i];
    return NULL;
}

static int meets(struct nk_rect a, struct nk_rect b) { return a.x < b.x + b.w && a.x + a.w > b.x && a.y < b.y + b.h && a.y + a.h > b.y; }

/* A runway's number behind the bar that shows the scale cannot be read. */
static void under_scale(void *ud, float x, float y, float w, float h, const char *z, struct nk_color col)
{
    const sbv_view *v = sbc_view(tab()->c);
    (void)col;
    if (tab()->apt != NULL && sbx_apt_find(tab()->apt, SBX_RUNWAY, z, NULL) >= 0 &&
        gw_in_rect(nk_rect(v->x + 8.0f, v->y + v->h - 34.0f, 146.0f, 28.0f), x + w / 2.0f, y + h / 2.0f)) {
        printf("runway %s is behind the scale\n", z);
        ++*(int *)ud;
    }
}

/* No label or name on another, none on an aircraft (`most`: where the map is so full that it cannot be helped), and none
 * behind what hangs over the map. */
static void labels_apart(const char *name, int most)
{
    const ctl *t = tab();
    int i, k, on = 0, over = 0, behind = 0;
    look_at_labels();
    for (i = 0; i < nlabel; i++) {
        for (k = 0; k < i; k++)
            if (meets(on_map[i].r, on_map[k].r)) {
                over++;
                printf("%s: label %llx on %llx\n", name, (unsigned long long)on_map[i].key, (unsigned long long)on_map[k].key);
            }
        for (k = 0; k < t->npose; k++) {
            double x, y;
            sbv_screen(sbc_view(t->c), sbc_xy(t->c, t->pose[k].at), &x, &y);
            if (meets(on_map[i].r, nk_rect((float)x - 5.0f, (float)y - 5.0f, 10.0f, 10.0f))) {
                on++;
                printf("%s: label %llx on aircraft %s\n", name, (unsigned long long)on_map[i].key, t->v->ac[k].callsign);
            }
        }
        behind += t->banner.w > 0.0f && meets(on_map[i].r, t->banner);
    }
    sbc_each_text(t->c, under_scale, &behind);
    CHECK(over == 0);
    CHECK(on <= most);
    CHECK(behind == 0);
}

static void picture(const char *name)
{
    char z[600];
    words k = {0, 0};
    const sbc_stats s = sbc_stat(tab()->c);
    const sbv_view *v = sbc_view(tab()->c);
    sbc_each_text(tab()->c, a_word, &k);
    labels_apart(name, 0);
    printf("%-26s map %4.0f x %3.0f: %3d words, %4d letters, %5u marks\n", name, (double)v->w, (double)v->h, k.n, k.letters,
           (unsigned)s.items);
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/map-%s.png", shots, name);
    (void)bn_shot(z);
}

static const int SIZE[][2] = {{1360, 860}, {1000, 620}, {900, 560}};

/* The same at three sizes of the window; then it is as it was. */
static void sizes(const char *name, const sbx_pt *at, double nm)
{
    int i;
    for (i = 0; i < 3; i++) {
        char z[80];
        bn_resize(SIZE[i][0], SIZE[i][1]);
        bn_frames(3);
        if (at != NULL)
            sbc_look(tab()->c, *at, nm);
        else
            sbc_fit_airport(tab()->c);
        bn_wait(0.8);
        snprintf(z, sizeof z, "%s-%d", name, SIZE[i][0]);
        picture(z);
    }
    bn_resize(SIZE[0][0], SIZE[0][1]);
    bn_wait(0.4);
}

/* "giveway ein123" with the one that is nearest to the aircraft selected, but so many feet from it, and moves on the ground. */
static void nearest_other(char *z, size_t cap, double from)
{
    const sbx_pt me = ctl_pose_of(tab(), tab()->sel)->at;
    double least = 1e12;
    int i;
    size_t k;
    for (i = 0; i < desk_nac; i++) {
        const ctl_pose *p = ctl_pose_of(tab(), desk_ac[i].session);
        const double d = p != NULL ? sbx_dist_ft(p->at, me) : 1e12;
        if (desk_ac[i].session == tab()->sel || !desk_ac[i].on_ground || desk_ac[i].st == SBX_ST_PARKED || d < from || d >= least)
            continue;
        least = d;
        snprintf(z, cap, "giveway %s", desk_ac[i].callsign);
    }
    for (k = 8; z[k] != '\0'; k++)
        z[k] = (char)(z[k] >= 'A' && z[k] <= 'Z' ? z[k] - 'A' + 'a' : z[k]);
}

static void click_row(const char *cs);

static void dublin(void)
{
    char z[60] = "giveway ";
    const sbx_pt apron = along(&eidw, "F1", 0.5);
    const v2_sbx_aircraft *a;
    char taxiing[12];
    sbx_pt at;
    /* few */
    at_airport(&eidw, 1360, 860);
    sim(NULL, "add i l j @401r a320");
    sim(NULL, "add i l j 28r 6 a320");
    sim(NULL, "add i s p @106 at76");
    nobody();
    sizes("few-far", NULL, 0);
    bn_close();
    /* an evening */
    at_airport(&eidw, 1360, 860);
    evening(14, 6, 4);
    printf("%d aircraft\n", desk_nac);
    nobody();
    sizes("many-far", NULL, 0);
    sizes("many-near", &apron, 0.6);
    sizes("many-close", &apron, 0.25);
    sizes("many-around", &eidw.s[0].pt[0], 24.0);
    a = in_state(SBX_ST_TAXI);
    gw_copy(taxiing, sizeof taxiing, a->callsign);
    pick(taxiing);
    bn_move(285.0f, 1.0f);
    sizes("taxiing-far", NULL, 0);
    at = ctl_pose_of(tab(), tab()->sel)->at;
    sizes("taxiing-near", &at, 0.6);
    a = in_state(SBX_ST_FINAL);
    pick(a->callsign);
    bn_move(285.0f, 1.0f);
    sizes("final-around", &eidw.s[0].pt[0], 24.0);
    a = in_state(SBX_ST_PARKED);
    pick(a->callsign);
    ctl_write(tab(), "push ");
    at = ctl_pose_of(tab(), tab()->sel)->at;
    bn_move(285.0f, 1.0f);
    sizes("push-near", &at, 0.35);
    ctl_write(tab(), "");
    pick(taxiing);
    ctl_write(tab(), "taxi ");
    bn_move(285.0f, 1.0f);
    sizes("taxi-begun-far", NULL, 0);
    ctl_write(tab(), "taxi 28l");
    bn_wait(0.5);
    sizes("taxi-far", NULL, 0);
    at = ctl_pose_of(tab(), tab()->sel)->at;
    sizes("taxi-near", &at, 0.6);
    /* a refusal comes from the simulation, and the line is back to choose another one */
    ctl_write(tab(), "giveway ");
    bn_wait(0.3);
    gw_copy(z, sizeof z, in_state(SBX_ST_PARKED)->callsign);
    bn_type(z);
    bn_wait(0.3);
    CHECK(tab()->other_ac == desk_find(z)->session); /* by hand it can be anyone */
    ctl_send_line(tab());
    bn_wait(1.0);
    printf("giving way to a parked one: %s: %s\n", tab()->line, tab()->toast.text);
    CHECK(tab()->toast_on && ctl_map_mode(tab()) == MAP_OTHER && strncmp(tab()->line, "giveway ", 8) == 0);
    nearest_other(z, sizeof z, 0.0);
    gw_upper(z);
    click_row(z + 8);
    bn_wait(0.5);
    CHECK(tab()->bad[0] == '\0' && tab()->other_ac == desk_find(z + 8)->session && tab()->sel == desk_find(taxiing)->session);
    ctl_send_line(tab());
    bn_wait(1.0);
    printf("to %s: %s\n", z + 8, tab()->toast_on ? tab()->toast.text : "done");
    ctl_write(tab(), "");
    /* whom it gives way to: being chosen, and chosen */
    ctl_write(tab(), "giveway ");
    bn_move(285.0f, 1.0f);
    sizes("other-near", &at, 0.6);
    ctl_write(tab(), "");
    nearest_other(z, sizeof z, 0.0);
    ctl_write(tab(), z);
    sizes("other-chosen-near", &at, 0.6);
    nearest_other(z, sizeof z, 1500.0);
    ctl_write(tab(), z);
    sizes("other-chosen-far", NULL, 0);
    gw_copy(z + strlen(z), sizeof z - strlen(z), " taxi 28l");
    ctl_write(tab(), z);
    bn_wait(0.5);
    sizes("other-way", NULL, 0);
    ctl_write(tab(), ""); /* it would be there again with its aircraft */
    a = in_state(SBX_ST_FINAL);
    pick(a->callsign);
    ctl_write(tab(), "visual 28r behind ");
    sizes("other-air", &eidw.s[0].pt[0], 24.0);
    ctl_write(tab(), "exit ");
    bn_move(285.0f, 1.0f);
    sizes("exit-far", NULL, 0);
    ctl_write(tab(), "");
    nobody();
    bn_chord(GK_INSERT, 0);
    bn_wait(0.5);
    sizes("add-far", NULL, 0);
    bn_chord(GK_ESC, 0);
    bn_frames(3);
    pick(taxiing);
    CHECK(tab()->line[0] == '\0');
    bn_type("p");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    bn_move(285.0f, 1.0f);
    sizes("paused-far", NULL, 0);
    bn_close();
}

/* The invented world as the session's data. */
static void world(void)
{
    const sbx_nav *n = nav_world();
    buf b;
    CHECK(n != NULL);
    buf_init(&b, SBX_NAV_FILE_MAX);
    CHECK(sbx_nav_write(n, &b) == 0);
    desk_shelve(V2_SBX_F_NAVDATA, "XXDB 2601", (const char *)b.p, b.len);
    CHECK(desk_navdata("XXDB 2601", 0) == 0);
    buf_free(&b);
    sbx_nav_drop(n);
    bn_wait(0.5);
}

static void by_procedures(void)
{
    static const char *const AT[] = {"LUMIX", "ROSDI", "NOLDA"};
    char cs[12], z[60];
    sbx_pt mid;
    int i;
    at_airport(&xxdb, 1360, 860);
    world();
    (void)sbx_apt_centre(&xxdb, &mid);
    for (i = 0; i < 3; i++) {
        snprintf(z, sizeof z, "add i l j %s %d A320", AT[i], 9000 - 2500 * i);
        sim(NULL, z);
    }
    sim(NULL, "departures 4");
    gw_copy(cs, sizeof cs, desk_ac[0].callsign);
    nobody();
    sizes("nav-nobody", &mid, 60.0);
    tab()->nav->layers = 15u;
    sizes("nav-layers", &mid, 60.0);
    tab()->nav->layers = 0;
    pick(cs);
    ctl_say(tab(), tab()->sel, "star lumi2r.lumix 28l");
    bn_wait(1.0);
    ctl_say(tab(), tab()->sel, "app i28l nolda");
    bn_wait(1.0);
    bn_move(285.0f, 1.0f);
    sizes("nav-selected", &mid, 60.0);
    tab()->nav->layers = 15u;
    sizes("nav-selected-layers", &mid, 60.0);
    tab()->nav->layers = 0;
    ctl_write(tab(), "dct ");
    bn_wait(0.5);
    sizes("nav-direct", &mid, 60.0);
    bn_close();
}

/* ---- what it says and does --------------------------------------------------------------- */

/* The invented field of the desk, with n aircraft that stand still in the air and on the ground. */
static void field(int w, int h, int n)
{
    bn_open(w, h, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(n);
    bn_frames(8);
    sbc_fit_airport(tab()->c);
    nobody();
}

static void put_at(const char *cs, double e, double n, int st)
{
    v2_sbx_aircraft *a = desk_find(cs);
    const sbx_pt p = desk_at(e, n);
    CHECK(a != NULL);
    if (a == NULL)
        return;
    a->lat_e7 = (int32_t)(p.lat * 1e7);
    a->lon_e7 = (int32_t)(p.lon * 1e7);
    a->st = (uint8_t)st;
    a->on_ground = st < SBX_ST_DEPARTING || st > SBX_ST_FINAL;
    a->gs_kt = st == SBX_ST_TAXI ? 12 : a->on_ground ? 0 : 180;
    a->vs_fpm = 0;
    a->alt_ft = a->on_ground ? 240 : 2500;
    a->waits_s = -1; /* a server that says who waits */
    a->waits = V2_SBX_WAITS_NO;
}

static void where(sbx_pt at, float *x, float *y)
{
    double dx, dy;
    sbv_screen(sbc_view(tab()->c), sbc_xy(tab()->c, at), &dx, &dy);
    *x = (float)dx;
    *y = (float)dy;
}

static void click(float x, float y, int button)
{
    bn_move(x, y);
    bn_frames(2);
    bn_press(button, 1);
    bn_press(button, 0);
    bn_frames(0);
}

/* The label of an aircraft, line by line with a blank between them, and the colour of the last one. */
typedef struct {
    struct nk_rect r;
    char z[120];
    struct nk_color col;
} read_label;

static void a_line(void *ud, float x, float y, float w, float h, const char *z, struct nk_color col)
{
    read_label *k = ud;
    size_t n = strlen(k->z);
    (void)w;
    (void)h;
    if (x < k->r.x || y < k->r.y || x > k->r.x + k->r.w || y > k->r.y + k->r.h)
        return;
    snprintf(k->z + n, sizeof k->z - n, "%s%s", n > 0 ? " " : "", z);
    k->col = col;
}

static const char *says(const char *cs)
{
    static read_label k;
    const v2_sbx_aircraft *a = desk_find(cs);
    const label *l;
    look_at_labels();
    l = a != NULL ? label_of(a->session) : NULL;
    memset(&k, 0, sizeof k);
    if (l == NULL)
        return "";
    k.r = l->r;
    sbc_each_text(tab()->c, a_line, &k);
    return k.z;
}

static int same_col(struct nk_color a, struct nk_color b) { return a.r == b.r && a.g == b.g && a.b == b.b; }

/* In the air: altitude, what it was told, speed. On the ground no more than the callsign, but of one that waits what for,
 * and under the mouse or selected its type. */
static void test_labels(void)
{
    v2_sbx_aircraft *a;
    char want[80], more[120];
    float x, y;
    field(1360, 860, 6);
    put_at("EIN12A", -6500.0, 4000.0, SBX_ST_FLYING);
    a = desk_find("EIN12A");
    a->want_alt = 5000;
    a->gs_kt = 210;
    a->vs_fpm = 1500;
    desk_tell();
    bn_wait(0.3);
    CHECK(strcmp(says("EIN12A"), "EIN12A 025\xe2\x86\x92" "050 210") == 0);
    a->want_alt = 2500; /* it is there */
    a->vs_fpm = 0;
    desk_tell();
    bn_wait(0.3);
    CHECK(strcmp(says("EIN12A"), "EIN12A 025 210") == 0);
    a->want_alt = -1;
    a->vs_fpm = -900;
    desk_tell();
    bn_wait(0.3);
    CHECK(strcmp(says("EIN12A"), "EIN12A 025\xe2\x86\x93 210") == 0);
    a->want_alt = 4000; /* told long ago: on final it goes down all the same */
    a->st = SBX_ST_FINAL;
    desk_tell();
    bn_wait(0.3);
    CHECK(strcmp(says("EIN12A"), "EIN12A 025\xe2\x86\x93 210") == 0);
    /* on the ground */
    put_at("EIN12A", 2700.0, -300.0, SBX_ST_TAXI);
    gw_copy(a->runway, sizeof a->runway, "28L");
    desk_tell();
    bn_wait(0.3);
    CHECK(strcmp(says("EIN12A"), "EIN12A") == 0);
    where(desk_at(2700.0, -300.0), &x, &y);
    bn_move(x, y);
    bn_wait(0.2);
    snprintf(more, sizeof more, "EIN12A %s \xe2\x86\x92" "28L", a->type);
    CHECK(strcmp(says("EIN12A"), more) == 0);
    nobody();
    CHECK(strcmp(says("EIN12A"), "EIN12A") == 0);
    pick("EIN12A");
    CHECK(strcmp(says("EIN12A"), more) == 0);
    nobody();
    a->st = SBX_ST_HOLD_SHORT; /* it waits for an instruction: what for, in amber */
    a->waits = V2_SBX_WAITS_YOU;
    a->waits_s = 10;
    gw_copy(a->hold_short, sizeof a->hold_short, "28L");
    desk_tell();
    bn_wait(0.3);
    snprintf(want, sizeof want, "EIN12A %s", bn_fill(T(gui_sweatbox_map_tag_short_of), "28L"));
    CHECK(strcmp(says("EIN12A"), want) == 0);
    {
        read_label k;
        memset(&k, 0, sizeof k);
        look_at_labels();
        CHECK(label_of(a->session) != NULL);
        k.r = label_of(a->session) != NULL ? label_of(a->session)->r : nk_rect(0, 0, 0, 0);
        sbc_each_text(tab()->c, a_line, &k);
        CHECK(same_col(k.col, GW_WARN));
    }
    bn_close();
}

/* What is written `name` on the map itself: how often, and how near two of them are. */
typedef struct {
    const char *name;
    int n;
    float x[40], y[40], nearest;
    struct nk_color col;
} written;

static void one_more(void *ud, float x, float y, float w, float h, const char *z, struct nk_color col)
{
    written *k = ud;
    const sbv_view *v = sbc_view(tab()->c);
    int i;
    (void)w;
    (void)h;
    if (strcmp(z, k->name) != 0 || x < v->x || x > v->x + v->w || y < v->y || y > v->y + v->h || k->n == 40)
        return;
    for (i = 0; i < k->n; i++)
        k->nearest = fminf(k->nearest, hypotf(x - k->x[i], y - k->y[i]));
    k->x[k->n] = x;
    k->y[k->n++] = y;
    k->col = col;
}

static written on_it(const char *name)
{
    written k;
    memset(&k, 0, sizeof k);
    k.name = name;
    k.nearest = 1e9f;
    sbc_each_text(tab()->c, one_more, &k);
    return k;
}

static int names_of(int kind)
{
    size_t i;
    int n = 0;
    for (i = 0; i < eidw.ns; i++)
        if ((int)eidw.s[i].kind == kind && sbx_apt_find(&eidw, SBX_TAXIWAY, eidw.s[i].name, NULL) < 0)
            n += on_it(eidw.s[i].name).n > 0;
    return n;
}

/* A large airport from far and near: a taxiway's name not twice near each other; stands and holding points have theirs
 * from near, under the mouse, and while a way or a place there is chosen. */
static void test_names(void)
{
    const sbx_pt apron = along(&eidw, "F1", 0.5);
    size_t i;
    int step, stand = -1, hold = -1;
    float x, y;
    at_airport(&eidw, 1360, 860);
    sim(NULL, "add i l j @401r a320");
    nobody();
    for (step = 0; step < 5; step++) {
        static const double NM[] = {3.0, 1.5, 0.8, 0.5, 0.3};
        int seen = 0;
        sbc_look(tab()->c, apron, NM[step]);
        bn_wait(0.3);
        for (i = 0; i < eidw.ns; i++)
            if (eidw.s[i].kind == SBX_TAXIWAY) {
                const written k = on_it(eidw.s[i].name);
                seen += k.n > 0;
                CHECK(k.nearest > 180.0f);
            }
        CHECK(seen > 4);
    }
    sbc_look(tab()->c, apron, 1.5);
    bn_wait(0.3);
    CHECK(names_of(SBX_HOLD) == 0 && names_of(SBX_PARKING) == 0);
    for (i = 0; i < eidw.ns; i++) { /* two in the middle of the map */
        const double off = sbx_dist_ft(eidw.s[i].pt[0], apron);
        if (eidw.s[i].kind == SBX_PARKING && off < 2500.0 && off > 700.0 && sbx_dist_ft(eidw.s[i].pt[0], eidw.s[(size_t)sbx_apt_find(&eidw, SBX_PARKING, "401R", NULL)].pt[0]) > 300.0)
            stand = (int)i;
        if (eidw.s[i].kind == SBX_HOLD && off < 2500.0)
            hold = (int)i;
    }
    CHECK(stand >= 0 && hold >= 0);
    if (stand < 0 || hold < 0)
        return;
    where(eidw.s[stand].pt[0], &x, &y);
    bn_move(x, y);
    bn_wait(0.2);
    CHECK(on_it(eidw.s[stand].name).n == 1 && names_of(SBX_PARKING) == 1);
    where(eidw.s[hold].pt[0], &x, &y);
    bn_move(x, y);
    bn_wait(0.2);
    CHECK(names_of(SBX_HOLD) == 1); /* its own, or that of another one at the same place */
    nobody();
    sbc_look(tab()->c, apron, 0.5); /* a little nearer: what a way needs is there while one is chosen */
    bn_wait(0.3);
    CHECK(names_of(SBX_HOLD) == 0 && names_of(SBX_PARKING) == 0);
    pick(desk_ac[0].callsign);
    ctl_write(tab(), "taxi ");
    sbc_look(tab()->c, eidw.s[(size_t)sbx_apt_find(&eidw, SBX_PARKING, "313C", NULL)].pt[0], 0.5);
    bn_move(285.0f, 1.0f);
    bn_wait(0.3);
    CHECK(names_of(SBX_PARKING) > 2);
    sbc_look(tab()->c, apron, 0.35);
    bn_wait(0.3);
    CHECK(names_of(SBX_HOLD) > 2);
    ctl_write(tab(), "");
    bn_wait(0.3);
    CHECK(names_of(SBX_HOLD) == 0);
    sbc_look(tab()->c, eidw.s[(size_t)sbx_apt_find(&eidw, SBX_PARKING, "313C", NULL)].pt[0], 0.5);
    bn_wait(0.3);
    CHECK(names_of(SBX_PARKING) == 0);
    nobody();
    sbc_look(tab()->c, eidw.s[stand].pt[0], 0.15);
    bn_wait(0.3);
    CHECK(names_of(SBX_PARKING) > 0); /* and from near always */
    bn_close();
}

/* The runway of the aircraft selected has the colour of its route: given, or being chosen. The others have none. */
static void test_runway(void)
{
    static const char *const ALL[] = {"10L", "28R", "10R", "28L", "19", "1"};
    size_t i;
    field(1360, 860, 6);
    put_at("EIN12A", 2700.0, -300.0, SBX_ST_TAXI);
    gw_copy(desk_find("EIN12A")->runway, 16, "10R");
    desk_tell();
    bn_wait(0.3);
    for (i = 0; i < 6; i++) {
        const written k = on_it(ALL[i]);
        CHECK(k.n == 1 && k.col.r > 200 && k.col.g > 200 && k.col.b > 200);
    }
    pick("EIN12A");
    CHECK(same_col(on_it("10R").col, NAV_GIVEN) && !same_col(on_it("10L").col, NAV_GIVEN));
    bn_type("taxi 10l");
    bn_wait(0.3);
    CHECK(same_col(on_it("10L").col, NAV_LOOKED) && !same_col(on_it("10R").col, NAV_GIVEN));
    bn_chord(GK_ESC, 0);
    bn_wait(0.3);
    CHECK(same_col(on_it("10R").col, NAV_GIVEN));
    nobody();
    CHECK(!same_col(on_it("10R").col, NAV_GIVEN));
    bn_close();
}

/* Labels stay on their side of an aircraft while everything moves: how often one goes to another place. */
static void test_steady(void)
{
    static struct {
        uint64_t ac;
        float x, y;
    } was[64];
    int f, i, k, nwas = 0, jumps = 0, looked = 0;
    at_airport(&eidw, 1360, 860);
    evening(14, 6, 4);
    nobody();
    for (f = 0; f < 600; f++) {
        int n = 0;
        static label now[64];
        bn_frames(1);
        look_at_labels();
        for (i = 0; i < tab()->npose && n < 64; i++) {
            const label *l = label_of(tab()->pose[i].id);
            float x, y;
            if (l == NULL)
                continue;
            where(tab()->pose[i].at, &x, &y);
            now[n].key = tab()->pose[i].id;
            now[n++].r = nk_rect(l->r.x - x, l->r.y - y, 0, 0);
        }
        for (i = 0; i < n; i++)
            for (k = 0; k < nwas; k++)
                if (was[k].ac == now[i].key) {
                    looked++;
                    jumps += hypotf(now[i].r.x - was[k].x, now[i].r.y - was[k].y) > 3.0f;
                }
        for (nwas = 0; nwas < n; nwas++) {
            was[nwas].ac = now[nwas].key;
            was[nwas].x = now[nwas].r.x;
            was[nwas].y = now[nwas].r.y;
        }
    }
    printf("ten seconds, %d labels: %d went to another place\n", looked / 600, jumps);
    CHECK(looked > 600 * 10);
    CHECK(jumps <= 6);
    bn_close();
}

/* The corner: three buttons, and the keys for closer and farther. */
static void test_corner(void)
{
    const char *const WHAT[] = {T(gui_sweatbox_map_fit_airport), T(gui_sweatbox_map_fit_all), T(gui_sweatbox_navigation_layers)};
    static const int WIDE[] = {1360, 1000, 900};
    static const int HIGH[] = {860, 620, 560};
    int i, k;
    for (i = 0; i < 3; i++) {
        const sbv_view *v;
        bn_text q;
        double ppf;
        float right = 0.0f;
        field(WIDE[i], HIGH[i], 16);
        pick("EIN12A");
        v = sbc_view(tab()->c);
        for (k = 0; k < 3; k++) {
            CHECK(bn_find(WHAT[k], 1, 0, &q) && q.r.y > v->y && q.r.y < v->y + 40.0f && q.r.x > right && q.r.x + q.r.w < v->x + v->w);
            right = q.r.x + q.r.w;
        }
        CHECK(!bn_find("+", 1, 0, &q) && !bn_find("\xe2\x88\x92", 1, 0, &q));
        ppf = v->ppf;
        bn_type("+");
        CHECK(v->ppf > ppf * 1.1 && tab()->line[0] == '\0');
        bn_type("-");
        CHECK(fabs(v->ppf / ppf - 1.0) < 1e-6 && tab()->line[0] == '\0');
        bn_type("say 5-3"); /* in a line it is what it is */
        CHECK(strcmp(tab()->line, "say 5-3") == 0 && fabs(v->ppf / ppf - 1.0) < 1e-6);
        bn_chord(GK_ESC, 0);
        CHECK(bn_click_on(WHAT[2]) && tab()->nav->layers_open);
        bn_click_on(WHAT[2]);
        CHECK(!tab()->nav->layers_open);
        sbc_look(tab()->c, desk_at(0, 0), 40.0);
        bn_click_on(WHAT[0]);
        bn_wait(0.5);
        CHECK(v->ppf > ppf * 0.5); /* it was a tenth of it */
        bn_close();
    }
}

/* Every mode is explained in one place, with a way out; what can be sent is sent from there, too. */
static void test_banner(void)
{
    static const int WIDE[] = {1360, 1000, 900};
    static const int HIGH[] = {860, 620, 560};
    const struct {
        const char *line, *more, *what, *brief;
    } M[] = {{"taxi ", "taxi 28r", T(gui_sweatbox_map_banner_taxi), T(gui_sweatbox_map_banner_taxi_short)},
             {"push ", "push", T(gui_sweatbox_map_banner_push), T(gui_sweatbox_map_banner_push_short)},
             {"cross ", "cross 19", T(gui_sweatbox_map_banner_cross), T(gui_sweatbox_map_banner_cross_short)}};
    size_t m;
    int i;
    for (i = 0; i < 3; i++) {
        bn_text q, stop;
        float x, y;
        int n;
        field(WIDE[i], HIGH[i], 16);
        put_at("EIN12A", -200.0, 900.0, SBX_ST_HOLD);
        desk_tell();
        bn_wait(0.3);
        pick("EIN12A");
        CHECK(tab()->banner.w == 0.0f && !bn_find(T(gui_sweatbox_map_cancel), 1, 0, &q));
        for (m = 0; m < sizeof M / sizeof M[0]; m++) {
            struct nk_rect at;
            ctl_write(tab(), M[m].line);
            bn_wait(0.3);
            CHECK(bn_find(M[m].what, 1, 0, &q) || bn_find(M[m].brief, 1, 0, &q));
            at = tab()->banner;
            CHECK(gw_in_rect(at, q.r.x, q.r.y) && at.y < sbc_view(tab()->c)->y + 60.0f);
            CHECK(bn_find(T(gui_sweatbox_map_cancel), 1, 0, &stop) && gw_in_rect(at, stop.r.x, stop.r.y));
            CHECK(!bn_find(sbx_cmd_what(sbx_cmd_find(M[m].line, strlen(M[m].line) - 1u), text_lang_now), 1, 0, &q)); /* not over the field as well */
            CHECK(bn_count(T(gui_sweatbox_control_send)) == (strcmp(M[m].more, "push") == 0 ? 2 : 1)); /* the field's own, and only with something to send */
            ctl_write(tab(), M[m].more);
            bn_wait(0.3);
            CHECK(bn_count(T(gui_sweatbox_control_send)) == 2);
            CHECK(tab()->banner.x == at.x && tab()->banner.y == at.y && tab()->banner.w == at.w);
            CHECK(bn_find(T(gui_sweatbox_map_cancel), 1, 0, &q) && q.r.x == stop.r.x && fabsf(q.r.y - stop.r.y) < 4.0f); /* it is where it was */
            n = desk_sent();
            bn_click(q.r.x + 5.0f, q.r.y + 5.0f);
            CHECK(tab()->line[0] == '\0' && tab()->banner.w == 0.0f && desk_sent() == n && tab()->sel != 0);
            ctl_write(tab(), M[m].more);
            bn_wait(0.5);
            CHECK(bn_find(T(gui_sweatbox_control_send), 1, 0, &q) && gw_in_rect(tab()->banner, q.r.x, q.r.y));
            bn_click(q.r.x + 5.0f, q.r.y + 5.0f);
            CHECK(desk_sent() == n + 1 && strstr(desk_last(), M[m].more) != NULL && tab()->line[0] == '\0');
            bn_wait(0.5);
        }
        /* one that cannot be done: why, once, and nothing to send */
        ctl_write(tab(), "taxi nowhere");
        bn_wait(0.5);
        CHECK(tab()->planned == -1 && bn_says(tab()->plan_err) && bn_count(T(gui_sweatbox_control_send)) == 1);
        ctl_write(tab(), "");
        /* a click in the banner is none on the map */
        ctl_write(tab(), "taxi ");
        bn_wait(0.3);
        bn_click(tab()->banner.x + 8.0f, tab()->banner.y + tab()->banner.h - 5.0f);
        CHECK(strcmp(tab()->line, "taxi ") == 0);
        bn_click_on(T(gui_sweatbox_map_cancel));
        /* what it may cross, by a click */
        ctl_write(tab(), "cross ");
        bn_wait(0.3);
        sbc_look(tab()->c, desk_at(1000.0, 1000.0), 2.0);
        bn_wait(0.2);
        where(desk_at(1775.0, 2150.0), &x, &y);
        click(x, y, 0);
        CHECK(strcmp(tab()->line, "cross 19") == 0);
        bn_click_on(T(gui_sweatbox_map_cancel));
        nobody();
        /* adding: each click is one, nothing waits to be sent */
        bn_chord(GK_INSERT, 0);
        bn_wait(0.5);
        CHECK(tab()->add_how == ADD_STAND || bn_click_on(T(gui_sweatbox_add_on_stand)));
        bn_wait(0.3);
        CHECK(bn_find(T(gui_sweatbox_map_banner_stand), 1, 0, &q) || bn_find(T(gui_sweatbox_map_banner_stand_short), 1, 0, &q));
        CHECK(bn_count(T(gui_sweatbox_control_send)) == 1 && bn_count(T(gui_sweatbox_map_cancel)) == 0);
        CHECK(bn_click_on(T(gui_sweatbox_map_close)) && tab()->side != SIDE_ADD && tab()->banner.w == 0.0f);
        CHECK(bn_cut_text() == 0);
        bn_close();
    }
}

/* Aircraft so near each other that the mouse is on all of them: each can be had, and the mouse shows whose turn it is. */
static void test_crowd(void)
{
    static const char *const CS[] = {"EIN12A", "RYR4CX", "BAW837"};
    static const double E[] = {-1000.0, -960.0, -1000.0}, N[] = {1700.0, 1700.0, 1610.0};
    const label *l;
    float x, y;
    int i, got = 0;
    field(1360, 860, 16);
    for (i = 0; i < 3; i++)
        put_at(CS[i], E[i], N[i], SBX_ST_HOLD);
    put_at("AFR61JK", -3900.0, 1700.0, SBX_ST_HOLD);
    desk_tell();
    bn_wait(0.5);
    where(desk_at(E[0] - 20.0, N[0]), &x, &y);
    click(x, y, 0);
    CHECK(tab()->sel == desk_find(CS[0])->session); /* the nearest */
    for (i = 0; i < 3; i++) { /* each has its turn, and the mouse says whose is next */
        int k, next = -1;
        bn_wait(0.5);
        for (k = 0; k < 3; k++) {
            if (tab()->sel == desk_find(CS[k])->session)
                got |= 1 << k;
            else if (strstr(says(CS[k]), desk_find(CS[k])->type) != NULL)
                next = k;
        }
        CHECK(next >= 0);
        click(x, y, 0);
        CHECK(next >= 0 && tab()->sel == desk_find(CS[next])->session);
    }
    CHECK(got == 7 && tab()->sel == desk_find(CS[0])->session);
    /* somewhere else and back: the nearest again */
    nobody();
    where(desk_at(E[1] + 20.0, N[1]), &x, &y);
    click(x, y, 0);
    CHECK(tab()->sel == desk_find(CS[1])->session);
    nobody();
    /* what the mouse is on says which one a click takes: also its label */
    bn_wait(0.3);
    look_at_labels();
    l = label_of(desk_find("AFR61JK")->session);
    CHECK(l != NULL);
    if (l != NULL) {
        const float lx = l->r.x + l->r.w * 0.5f, ly = l->r.y + 6.0f;
        CHECK(strcmp(says("AFR61JK"), "AFR61JK") == 0);
        bn_move(lx, ly);
        bn_wait(0.2);
        CHECK(strstr(says("AFR61JK"), desk_find("AFR61JK")->type) != NULL);
        click(lx, ly, 0);
        CHECK(tab()->sel == desk_find("AFR61JK")->session);
    }
    bn_close();
}

/* The right button: on an aircraft it is for that one, also while a way is chosen for another, which is kept; anywhere else
 * it does what it did. */
static void test_right(void)
{
    float x, y;
    char was[80];
    field(1360, 860, 16);
    put_at("EIN12A", -1000.0, 1700.0, SBX_ST_HOLD);
    put_at("AFR61JK", -3900.0, 1700.0, SBX_ST_HOLD);
    desk_tell();
    bn_wait(0.5);
    where(desk_at(-1000.0, 1700.0), &x, &y);
    click(x, y, 1);
    CHECK(tab()->sel == desk_find("EIN12A")->session && tab()->line[0] == '\0');
    bn_wait(0.5);
    bn_chord(GK_ESC, 0); /* its menu, or where there is none the selection */
    bn_wait(0.3);
    pick("EIN12A");
    ctl_write(tab(), "taxi 28l");
    bn_wait(0.5);
    where(desk_at(700.0, -1900.0), &x, &y); /* on B */
    click(x, y, 1);
    printf("right click: %s\n", tab()->line);
    CHECK(strstr(tab()->line, " hs b") != NULL);
    gw_copy(was, sizeof was, tab()->line);
    where(desk_at(-3900.0, 1700.0), &x, &y);
    click(x, y, 1);
    CHECK(tab()->sel == desk_find("AFR61JK")->session && tab()->line[0] == '\0');
    bn_wait(0.5);
    bn_chord(GK_ESC, 0);
    bn_wait(0.3);
    pick("EIN12A");
    CHECK(strcmp(tab()->line, was) == 0);
    ctl_write(tab(), "");
    bn_wait(0.3);
    where(desk_at(700.0, -1900.0), &x, &y); /* and with nothing begun: there */
    click(x, y, 1);
    CHECK(strncmp(tab()->line, "taxi ", 5) == 0 && tab()->route.n == 1);
    bn_close();
}

/* ---- an instruction that names another aircraft -------------------------------------------------- */

/* A click on its row in the list. */
static void click_row(const char *cs)
{
    bn_text q;
    int i, done = 0;
    for (i = 0; !done && bn_find(cs, 1, i, &q); i++)
        if (q.r.x < sbc_view(tab()->c)->x) {
            click(q.r.x + 4.0f, q.r.y + 4.0f, 0);
            done = 1;
        }
    CHECK(done);
}

static void over(const char *cs, float *x, float *y)
{
    const ctl_pose *p = ctl_pose_of(tab(), desk_find(cs)->session);
    CHECK(p != NULL);
    where(p != NULL ? p->at : desk_at(0.0, 0.0), x, y);
}

static void click_ac(const char *cs)
{
    float x, y;
    over(cs, &x, &y);
    click(x, y, 0);
}

static int alpha_of(const char *cs)
{
    static read_label k;
    const label *l;
    look_at_labels();
    l = label_of(desk_find(cs)->session);
    memset(&k, 0, sizeof k);
    if (l == NULL)
        return 0;
    k.r = l->r;
    sbc_each_text(tab()->c, a_line, &k);
    return k.col.a;
}

/* Nothing was sent and nobody else is selected; the line, and whether there is something to send from the banner. */
static int still(const char *line, uint64_t sel, int sent, int can_send)
{
    bn_text q;
    int i, in = 0;
    for (i = 0; bn_find(T(gui_sweatbox_control_send), 1, i, &q); i++)
        in += gw_in_rect(tab()->banner, q.r.x, q.r.y);
    if (strcmp(tab()->line, line) != 0 || tab()->sel != sel || desk_sent() != sent || in != can_send)
        printf("line \"%s\", %d sent, %d to send\n", tab()->line, desk_sent() - sent, in);
    return strcmp(tab()->line, line) == 0 && tab()->sel == sel && desk_sent() == sent && in == can_send;
}

static void others(int w, int h)
{
    static const char *const CS[] = {"EIN12A", "RYR4CX", "SAS1Q", "BAW837", "AFR61JK", "DLH4WN"};
    size_t k;
    int i, n = 0;
    bn_open(w, h, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    desk_scene(16);
    for (i = 0; i < desk_nac; i++) /* no more than have their rows in view */
        for (k = 0; k < sizeof CS / sizeof CS[0]; k++)
            if (strcmp(desk_ac[i].callsign, CS[k]) == 0)
                desk_ac[n++] = desk_ac[i];
    desk_nac = n;
    bn_frames(8);
    nobody();
    put_at("EIN12A", -200.0, 900.0, SBX_ST_HOLD);
    put_at("RYR4CX", -1500.0, 1700.0, SBX_ST_TAXI);
    put_at("SAS1Q", 700.0, 300.0, SBX_ST_HOLD);
    put_at("BAW837", -2300.0, 700.0, SBX_ST_PARKED);
    put_at("AFR61JK", 1200.0, 2300.0, SBX_ST_FINAL);
    put_at("DLH4WN", -900.0, 2700.0, SBX_ST_FINAL);
    desk_tell();
    bn_wait(0.5);
    pick("EIN12A");
    sbc_look(tab()->c, desk_at(-500.0, 1300.0), 1.3);
    bn_wait(0.6);
}

/* "Give way to…" and the like: a click on the other aircraft, wherever it is, puts it into the line. */
static void test_other(void)
{
    static const int WIDE[] = {1360, 1000, 900}, HIGH[] = {860, 620, 560};
    const struct {
        const char *line, *what;
    } M[] = {{"giveway ", T(gui_sweatbox_map_banner_gives_way)}, {"follow ", T(gui_sweatbox_map_banner_follows)}, {"gw", T(gui_sweatbox_map_banner_gives_way)}};
    char z[120];
    size_t m;
    int i, n;
    for (i = 0; i < 3; i++) {
        const label *l;
        uint64_t me;
        bn_text q;
        float x, y;
        others(WIDE[i], HIGH[i]);
        me = tab()->sel;
        n = desk_sent();
        for (m = 0; m < sizeof M / sizeof M[0]; m++) {
            const char *way = strcmp(M[m].line, "gw") == 0 ? "gw " : M[m].line;
            int lit;
            ctl_write(tab(), M[m].line);
            nobody_near();
            CHECK(ctl_map_mode(tab()) == MAP_OTHER);
            CHECK(bn_find(M[m].what, 1, 0, &q) || bn_find(T(gui_sweatbox_map_banner_other_short), 1, 0, &q));
            CHECK(gw_in_rect(tab()->banner, q.r.x, q.r.y));
            CHECK(still(M[m].line, me, n, 0));
            CHECK(tab()->offer_shut);
            /* who cannot be meant is quieter, and is not taken; nor is it selected */
            lit = alpha_of("RYR4CX");
            CHECK(lit > 200 && alpha_of("SAS1Q") > 200 && alpha_of("AFR61JK") < lit && alpha_of("DLH4WN") < lit);
            click_ac("EIN12A");
            click_ac("BAW837");
            click_ac("AFR61JK");
            click_row("BAW837");
            click_row("EIN12A");
            CHECK(still(M[m].line, me, n, 0));
            /* the mouse says it, a click does it, and does not send it */
            over("RYR4CX", &x, &y);
            bn_move(x, y);
            bn_wait(0.2);
            snprintf(z, sizeof z, "%s", bn_fill(way[0] == 'f' ? T(gui_sweatbox_map_click_follows) : T(gui_sweatbox_map_click_gives_way), "RYR4CX"));
            CHECK(bn_find(z, 1, 0, &q));
            snprintf(z, sizeof z, "other-hover-%d", WIDE[i]);
            if (m == 0)
                picture(z);
            click(x, y, 0);
            bn_wait(0.5);
            snprintf(z, sizeof z, "%sryr4cx", way);
            CHECK(still(z, me, n, 1) && tab()->other_ac == desk_find("RYR4CX")->session);
            click(x, y, 0); /* once more, later: the same */
            bn_wait(0.5);
            CHECK(still(z, me, n, 1));
            /* another one, by its label and by its row */
            nobody_near();
            look_at_labels();
            l = label_of(desk_find("SAS1Q")->session);
            CHECK(l != NULL);
            if (l != NULL)
                click(l->r.x + l->r.w * 0.5f, l->r.y + 6.0f, 0);
            bn_wait(0.5);
            snprintf(z, sizeof z, "%ssas1q", way);
            CHECK(still(z, me, n, 1));
            click_row("RYR4CX");
            bn_wait(0.5);
            snprintf(z, sizeof z, "%sryr4cx", way);
            CHECK(still(z, me, n, 1));
            nobody_near();
            labels_apart("other", 0);
            CHECK(bn_cut_text() == 0);
            /* Cancel and Esc, and the next click selects again */
            if (m == 0)
                CHECK(bn_click_on(T(gui_sweatbox_map_cancel)));
            else
                bn_chord(GK_ESC, 0);
            CHECK(still("", me, n, 0) && tab()->banner.w == 0.0f);
            bn_wait(0.5);
        }
        /* two clicks send, on the map and in the list; Enter and the button too */
        ctl_write(tab(), "giveway ");
        bn_wait(0.5);
        click_ac("SAS1Q");
        click_ac("SAS1Q");
        CHECK(desk_sent() == n + 1 && strstr(desk_last(), "giveway sas1q") != NULL && tab()->line[0] == '\0' && tab()->sel == me);
        bn_wait(0.6);
        ctl_write(tab(), "follow ");
        bn_wait(0.5);
        click_ac("RYR4CX"); /* two at once, but not on the same one */
        click_ac("SAS1Q");
        CHECK(still("follow sas1q", me, n + 1, 1));
        bn_wait(0.6);
        click_row("RYR4CX");
        click_row("RYR4CX");
        CHECK(desk_sent() == n + 2 && strstr(desk_last(), "follow ryr4cx") != NULL && tab()->line[0] == '\0' && tab()->sel == me);
        bn_wait(0.6);
        ctl_write(tab(), "giveway ");
        bn_wait(0.3);
        click_ac("SAS1Q");
        bn_key(NK_KEY_ENTER);
        bn_frames(2);
        CHECK(desk_sent() == n + 3 && tab()->line[0] == '\0' && tab()->sel == me);
        /* another instruction for it ends it, one for the session does not */
        ctl_write(tab(), "giveway ryr4cx");
        bn_wait(0.3);
        ctl_say(tab(), 0, "p");
        CHECK(strcmp(tab()->line, "giveway ryr4cx") == 0);
        ctl_say(tab(), me, "hold");
        CHECK(tab()->line[0] == '\0');
        bn_close();
    }
}

/* A label does not go from under the mouse, neither for what more it says then nor for the note beside the mouse: else it
 * could not be clicked. */
static void test_label_stays(void)
{
    static const char *const LINE[] = {"", "giveway "};
    int i, k, m, seen = 0, went = 0;
    field(900, 560, 16);
    put_at("EIN12A", -200.0, 900.0, SBX_ST_HOLD);
    put_at("RYR4CX", -1500.0, 1700.0, SBX_ST_TAXI);
    put_at("SAS1Q", 700.0, 300.0, SBX_ST_HOLD);
    put_at("AFR61JK", -700.0, 1300.0, SBX_ST_CLEAR);
    put_at("EIN9KR", -400.0, 500.0, SBX_ST_HOLD);
    desk_tell();
    pick("EIN12A");
    for (m = 0; m < 2; m++) {
        ctl_write(tab(), LINE[m]);
        for (i = 0; i < 12; i++) {
            sbc_look(tab()->c, desk_at(-700.0 + 130.0 * (i % 4), 700.0 + 250.0 * (i / 4)), 0.7 + 0.2 * (i % 3));
            nobody_near();
            bn_wait(0.4);
            for (k = 0; k < desk_nac; k++) {
                const label *l;
                float x, y;
                look_at_labels();
                l = label_of(desk_ac[k].session);
                if (l == NULL)
                    continue;
                x = l->r.x + l->r.w * (k & 1 ? 0.2f : 0.7f);
                y = l->r.y + l->r.h * (i & 1 ? 0.2f : 0.8f);
                bn_move(x, y);
                bn_wait(0.2);
                look_at_labels();
                l = label_of(desk_ac[k].session);
                seen++;
                if (l == NULL || !gw_in_rect(l->r, x, y)) {
                    went++;
                    printf("the label of %s went away from the mouse\n", desk_ac[k].callsign);
                }
                nobody_near();
            }
        }
    }
    printf("%d labels under the mouse, %d went away\n", seen, went);
    CHECK(seen > 60 && went == 0);
    bn_close();
}

/* A click anywhere on the pavement of a runway plans the way onto it, lined up in the direction in use: also where the line of a taxiway
 * leads over it, and beside its middle. Near the threshold of the other end it is that one. */
static void test_lines_up(void)
{
    static const char *const RW[] = {"10L", "10R", "16"};
    static const struct { const char *wind, *use[3]; } W[] = {{"wind 280/12", {"28R", "28L", "34"}}, {"wind 110/12", {"10L", "10R", "16"}}};
    size_t i, k, crossings = 0, clicks = 0;
    int f, side, n;
    at_airport(&eidw, 1360, 860);
    sim(NULL, "add i l j @401r a320");
    bn_wait(0.5);
    pick(desk_ac[0].callsign);
    for (i = 0; i < 2; i++) {
        sim(NULL, W[i].wind);
        bn_wait(1.2);
        for (k = 0; k < 3; k++) {
            const int at = sbx_apt_find(&eidw, SBX_RUNWAY, RW[k], NULL);
            const sbx_surface *rw = &eidw.s[at];
            const double course = sbx_bearing(rw->pt[0], rw->pt[rw->npt - 1u]), len = sbx_dist_nm(rw->pt[0], rw->pt[rw->npt - 1u]);
            for (f = 2; f <= 98; f += 4)
                for (side = -1; side <= 1; side++) {
                    const sbx_pt mid = sbx_offset(rw->pt[0], course, len * f / 100.0), to = sbx_offset(mid, course + 90.0, side * 55.0 / 6076.12);
                    const int far_end = strcmp(W[i].use[k], rw->name) != 0;
                    const char *end = far_end ? (f < 15 ? rw->name : rw->name2) : f > 85 ? rw->name2 : rw->name;
                    const char *line = tab()->line;
                    const sbx_route *p = &tab()->plan;
                    float x, y;
                    sbc_hit h;
                    size_t q;
                    int other = 0;
                    for (q = 0; q < eidw.ns; q++) /* where two cross, it can be either */
                        other |= (int)q != at && eidw.s[q].kind == SBX_RUNWAY && fabs(sbx_dist_nm(eidw.s[q].pt[0], to) + sbx_dist_nm(to, eidw.s[q].pt[eidw.s[q].npt - 1u]) -
                                                                                     sbx_dist_nm(eidw.s[q].pt[0], eidw.s[q].pt[eidw.s[q].npt - 1u])) < 0.005;
                    if (f == 14 || f == 86 || other) /* nor at the border between the two ends */
                        continue;
                    sbc_look(tab()->c, mid, 0.35);
                    bn_wait(0.1);
                    ctl_write(tab(), "taxi ");
                    where(to, &x, &y);
                    crossings += sbc_pick(tab()->c, x, y, 16.0, SBC_ON_ANY, &h) && h.on == SBC_ON_TAXIWAY;
                    n = desk_sent();
                    click(x, y, 0);
                    bn_wait(0.1);
                    clicks++;
                    if (strlen(line) < 6u || !sbxt_ieq(slice_cstr(line + strlen(line) - strlen(end)), end) || tab()->planned != 1 || p->npt < 2u ||
                        fabs(sbx_angle(sbx_bearing(p->pt[p->npt - 2u], p->pt[p->npt - 1u]), course + (end == rw->name ? 0.0 : 180.0))) > 3.0) {
                        printf("%s, %s at %d%%, side %d: \"%s\", not to %s, or not lined up\n", W[i].wind, RW[k], f, side, line, end);
                        CHECK(0);
                    }
                    CHECK(desk_sent() == n);
                    ctl_write(tab(), "");
                }
        }
    }
    printf("%u clicks on runways, %u of them on the line of a taxiway\n", (unsigned)clicks, (unsigned)crossings);
    CHECK(crossings > 10);
    bn_close();
}

/* By hand it is as it was; and behind the callsign can be a route, which is clicked as always. */
static void test_other_way(void)
{
    uint64_t me;
    float x, y;
    int n;
    others(1360, 860);
    me = tab()->sel;
    bn_type("giveway ry");
    bn_wait(0.3);
    CHECK(ctl_map_mode(tab()) == MAP_OTHER && tab()->hint.n == 1 && !tab()->offer_shut);
    CHECK(tab()->other_ac == desk_find("RYR4CX")->session || tab()->other_ac == 0);
    bn_key(NK_KEY_TAB);
    bn_wait(0.3);
    CHECK(strcmp(tab()->line, "giveway RYR4CX ") == 0 && ctl_map_mode(tab()) == MAP_OTHER);
    CHECK(tab()->other_ac == desk_find("RYR4CX")->session);
    bn_type("taxi ");
    bn_wait(0.3);
    CHECK(ctl_map_mode(tab()) == MAP_TAXI && tab()->other_ac == desk_find("RYR4CX")->session); /* still marked */
    ctl_write(tab(), "giveway ryr4cx taxi ");
    bn_wait(0.3);
    n = desk_sent();
    where(desk_at(1775.0, 2150.0), &x, &y); /* the runway */
    click(x, y, 0);
    bn_wait(0.5);
    printf("behind another one: %s\n", tab()->line);
    CHECK(strncmp(tab()->line, "giveway ryr4cx taxi ", 20) == 0 && tab()->line[20] != '\0');
    CHECK(tab()->route.n == 1 && tab()->planned == 1 && tab()->sel == me && desk_sent() == n);
    {
        char was[sizeof tab()->line];
        size_t len;
        gw_copy(was, sizeof was, tab()->line);
        where(desk_at(700.0, -1900.0), &x, &y); /* on B: hold short there */
        click(x, y, 1);
        printf("and held short: %s\n", tab()->line);
        CHECK(strstr(tab()->line, " hs b") != NULL && strncmp(tab()->line, "giveway ryr4cx taxi ", 20) == 0);
        bn_wait(0.3);
        bn_key(NK_KEY_BACKSPACE); /* a click at a time */
        bn_frames(2);
        CHECK(strcmp(tab()->line, was) == 0);
        bn_key(NK_KEY_BACKSPACE);
        bn_frames(2);
        CHECK(strncmp(tab()->line, "giveway ryr4cx taxi", 19) == 0 && tab()->line[19 + strspn(tab()->line + 19, " ")] == '\0');
        ctl_write(tab(), "giveway ryr4cx taxi 28r a"); /* by hand: a word at a time, and no more than the route */
        bn_wait(0.3);
        where(desk_at(-3600.0, 3300.0), &x, &y);
        for (len = 0; len < 4u; len++) {
            click(x, y, 1);
            bn_wait(0.2);
        }
        CHECK(strcmp(tab()->line, "giveway ryr4cx taxi ") == 0);
    }
    /* sent as one, and the way is there until the server shows it */
    ctl_write(tab(), "giveway ryr4cx taxi ");
    bn_wait(0.5);
    n = desk_sent();
    where(desk_at(1775.0, 2150.0), &x, &y);
    click(x, y, 0);
    click(x, y, 0);
    CHECK(desk_sent() == n + 1 && strstr(desk_last(), "giveway ryr4cx taxi ") != NULL && tab()->line[0] == '\0');
    CHECK(tab()->gone[0].ac == me && !tab()->gone[0].push);
    /* two on top of each other: each can be had, and a double click is for one of them */
    put_at("SAS1Q", -1480.0, 1690.0, SBX_ST_HOLD);
    desk_tell();
    bn_wait(0.6);
    ctl_write(tab(), "giveway ");
    bn_wait(0.5);
    over("RYR4CX", &x, &y);
    click(x - 1.0f, y - 1.0f, 0);
    CHECK(strcmp(tab()->line, "giveway ryr4cx") == 0);
    bn_wait(0.5);
    click(x - 1.0f, y - 1.0f, 0);
    CHECK(strcmp(tab()->line, "giveway sas1q") == 0 && tab()->sel == me);
    bn_wait(0.5);
    n = desk_sent();
    click(x - 1.0f, y - 1.0f, 0);
    click(x - 1.0f, y - 1.0f, 0);
    CHECK(desk_sent() == n + 1 && strstr(desk_last(), "giveway ryr4cx") != NULL && tab()->line[0] == '\0' && tab()->sel == me);
    /* a push back, too */
    bn_wait(0.5);
    ctl_write(tab(), "follow ryr4cx push ");
    CHECK(ctl_map_mode(tab()) == MAP_PUSH);
    bn_close();
}

/* In the air: whom it stays behind on a visual approach. And one that is not in view is at the edge. */
static void test_other_air(void)
{
    struct nk_rect r;
    uint64_t me;
    bn_text q;
    int n;
    sbc_stats without;
    sbx_pt at;
    others(1360, 860);
    pick("AFR61JK");
    me = tab()->sel;
    n = desk_sent();
    ctl_write(tab(), "visual 28l behind ");
    nobody_near();
    CHECK(ctl_map_mode(tab()) == MAP_OTHER && bn_find(T(gui_sweatbox_map_banner_behind), 1, 0, &q));
    CHECK(still("visual 28l behind ", me, n, 0)); /* "28l" alone is nothing to send yet */
    CHECK(alpha_of("RYR4CX") < 200 && alpha_of("DLH4WN") > 200);
    click_ac("RYR4CX");
    CHECK(still("visual 28l behind ", me, n, 0));
    click_ac("DLH4WN");
    bn_wait(0.5);
    CHECK(still("visual 28l behind dlh4wn", me, n, 1));
    ctl_write(tab(), "visual 28l");
    CHECK(ctl_map_mode(tab()) == MAP_SELECTS);
    ctl_write(tab(), "giveway "); /* not in the air */
    CHECK(ctl_map_mode(tab()) == MAP_SELECTS);
    ctl_write(tab(), "follow ");
    CHECK(ctl_map_mode(tab()) == MAP_OTHER);
    click_row("DLH4WN"); /* it does not land: nobody can follow it (sbxui_panel.c has one that does) */
    CHECK(still("follow ", me, n, 0));
    /* chosen in the list, and not in view */
    ctl_write(tab(), "visual 28l behind ");
    sbc_look(tab()->c, desk_at(1200.0, 2300.0), 0.12);
    bn_wait(0.6);
    click_row("DLH4WN");
    bn_wait(0.5);
    CHECK(still("visual 28l behind dlh4wn", me, n, 1));
    {
        int i, at_edge = 0;
        for (i = 0; bn_find("DLH4WN ", 0, i, &q); i++)
            if (bn_like(q.text, bn_fill(T(gui_sweatbox_map_away), "DLH4WN", "*"))) {
                at_edge = 1;
                r = q.r;
            }
        CHECK(at_edge);
        picture("other-edge");
        if (at_edge) { /* a click shows it, and changes nothing */
            float x, y;
            click(r.x + 3.0f, r.y + 5.0f, 0);
            bn_wait(1.0);
            over("DLH4WN", &x, &y);
            CHECK(fabsf(x - (sbc_view(tab()->c)->x + sbc_view(tab()->c)->w / 2.0f)) < 60.0f);
            CHECK(still("visual 28l behind dlh4wn", me, n, 1));
        }
    }
    bn_chord(GK_ESC, 0);
    /* whom it waits for: a thin line, without a word */
    pick("EIN12A");
    sbc_look(tab()->c, desk_at(-400.0, 1200.0), 1.3);
    nobody_near();
    without = sbc_stat(tab()->c);
    {
        v2_sbx_aircraft *a = desk_find("EIN12A");
        a->waits = V2_SBX_WAITS_BEHIND;
        a->waits_s = 10;
        snprintf(a->behind, sizeof a->behind, "RYR4CX");
        desk_tell();
    }
    bn_wait(0.6);
    CHECK(sbc_stat(tab()->c).items > without.items);
    at = desk_at(-500.0, 1300.0);
    sizes("waits-behind", &at, 1.3);
    bn_close();
}

/* ---- under what hangs over the map ---------------------------------------------------------- */

static struct nk_rect cover[20];
static int ncover, hidden;
static const char *hidden_when;

static void a_cover(void *ud, struct nk_rect r)
{
    const sbv_view *v = sbc_view(tab()->c);
    (void)ud;
    if (ncover < 20 && r.w > 10.0f && r.h > 10.0f && (r.w < v->w || r.h < v->h)) /* not the edges to drag, nor all of it */
        cover[ncover++] = r;
}

/* A text of the map that is partly behind something. Not the scale's own: a list may hang over that. */
static void a_text(void *ud, float x, float y, float w, float h, const char *z, struct nk_color col)
{
    const sbv_view *v = sbc_view(tab()->c);
    const struct nk_rect r = nk_rect(x + 0.5f, y + 1.0f, w - 1.0f, h - 2.0f);
    int i;
    (void)col;
    if (fabsf(x - (v->x + 19.0f)) < 0.6f && fabsf(y - (v->y + v->h - 30.0f)) < 0.6f)
        return;
    for (i = 0; i < ncover; i++) {
        if (!meets(r, cover[i]))
            continue;
        if (++*(int *)ud <= 3)
            printf("%s: \"%s\" at %.0f %.0f %.0fx%.0f is behind %d of %d: %.0f %.0f %.0fx%.0f\n", hidden_when, z, (double)x, (double)y, (double)w,
                   (double)h, i, ncover, (double)cover[i].x, (double)cover[i].y, (double)cover[i].w, (double)cover[i].h);
    }
}

static int texts_hidden(const char *when)
{
    int n = 0;
    ncover = 0;
    hidden_when = when;
    sbc_each_cover(tab()->c, a_cover, NULL);
    sbc_each_text(tab()->c, a_text, &n);
    hidden += n > 0;
    return n;
}

static uint64_t dice = 88172645463325252u;
static unsigned rnd(unsigned n)
{
    dice ^= dice << 13;
    dice ^= dice >> 7;
    dice ^= dice << 17;
    return (unsigned)((dice >> 11) % n);
}

/* The same with fixes, airways and procedures, their labels, and the list of the layers open. */
static int under_layers(int size)
{
    static const char *const LINES[] = {"", "", "dct ", "dct nolda", "hold ", "zzz"};
    static const double NM[] = {4.0, 14.0, 40.0, 90.0};
    static const char *const AT[] = {"LUMIX", "ROSDI", "NOLDA"};
    const int before = hidden;
    int i;
    sbx_pt mid;
    char z[120];
    at_airport(&xxdb, SIZE[size][0], SIZE[size][1]);
    world();
    (void)sbx_apt_centre(&xxdb, &mid);
    for (i = 0; i < 6; i++) {
        snprintf(z, sizeof z, "add i l j %s %d A320", AT[i % 3], 9000 - 1100 * i);
        sim(NULL, z);
    }
    sim(NULL, "departures 4");
    pick(desk_ac[0].callsign);
    ctl_say(tab(), tab()->sel, "star lumi2r.lumix 28l");
    bn_wait(1.0);
    for (i = 0; i < 80; i++) {
        const unsigned who = rnd(8), what = rnd(sizeof LINES / sizeof LINES[0]), across = rnd(4), side = rnd(360), away = rnd(100);
        const unsigned mx = rnd((unsigned)SIZE[size][0]), my = rnd((unsigned)SIZE[size][1]);
        ctl_select(tab(), who > 5u ? 0 : desk_ac[who / 2u].session, 0);
        ctl_write(tab(), who > 5u ? "" : LINES[what]);
        tab()->nav->layers = rnd(2) ? rnd(16) : 0;
        tab()->nav->layers_open = rnd(4) == 0;
        sbc_look(tab()->c, sbx_offset(mid, side, NM[across] * away / 160.0), NM[across]);
        bn_move((float)mx, (float)my);
        bn_wait(0.5);
        snprintf(z, sizeof z, "layers %d-%d \"%s\" %.0f NM", SIZE[size][0], i, LINES[what], NM[across]);
        if (texts_hidden(z) > 0 && shots != NULL && hidden < 12) {
            char file[600];
            snprintf(file, sizeof file, "%s/under-%d.png", shots, hidden);
            (void)bn_shot(file);
        }
    }
    bn_close();
    return hidden - before;
}

/* No name, label, sign or note is half under the banner, the buttons, the scale or a list: anywhere, in every mode. */
static void test_nothing_under(void)
{
    static const char *const LINES[] = {"", "", "taxi ", "taxi 28l", "push ", "exit ", "cross ", "giveway ", "zzz", "taxi zzz"};
    int size, i;
    hidden = 0;
    for (size = 0; size < 3; size++) {
        at_airport(&eidw, SIZE[size][0], SIZE[size][1]);
        evening(8, 4, 5);
        for (i = 0; i < 120; i++) {
            const unsigned who = rnd((unsigned)desk_nac + 1u), what = rnd(sizeof LINES / sizeof LINES[0]), across = rnd(5), side = rnd(360), away = rnd(100);
            const unsigned mx = rnd((unsigned)SIZE[size][0]), my = rnd((unsigned)SIZE[size][1]);
            static const double NM[] = {0.25, 0.7, 1.6, 4.0, 14.0};
            sbx_pt mid;
            char z[120];
            (void)sbx_apt_centre(&eidw, &mid);
            ctl_select(tab(), who < (unsigned)desk_nac ? desk_ac[who].session : 0, 0);
            ctl_write(tab(), who < (unsigned)desk_nac ? LINES[what] : "");
            if (i % 9 == 0)
                bn_chord(GK_INSERT, 0);
            sbc_look(tab()->c, sbx_offset(mid, side, NM[across] * away / 160.0 + (across < 2u ? 0.5 * away / 100.0 : 0.0)), NM[across]);
            bn_move((float)mx, (float)my);
            bn_wait(0.5);
            snprintf(z, sizeof z, "%d-%d %s \"%s\" %.1f NM", SIZE[size][0], i, who < (unsigned)desk_nac ? desk_ac[who].callsign : "nobody", LINES[what],
                     NM[across]);
            if (texts_hidden(z) > 0 && shots != NULL && hidden < 12) {
                char file[600];
                snprintf(file, sizeof file, "%s/under-%d.png", shots, hidden);
                (void)bn_shot(file);
            }
            if (tab()->side == SIDE_ADD)
                bn_chord(GK_ESC, 0);
        }
        bn_close();
        (void)under_layers(size);
    }
    printf("%d of 600 with a text behind something\n", hidden);
    CHECK(hidden == 0);
}

static int stands_on_way;

/* Does the way that is being chosen go through it? */
static int way_through(struct nk_rect r)
{
    const sbx_route *w = &tab()->plan;
    const sbv_view *v = sbc_view(tab()->c);
    sbv_rect q;
    size_t i;
    q.x = r.x + 1.0f, q.y = r.y + 1.0f, q.w = r.w - 2.0f, q.h = r.h - 2.0f;
    for (i = 1; i < w->npt; i++) {
        double x0, y0, x1, y1;
        sbv_screen(v, sbc_xy(tab()->c, w->pt[i - 1u]), &x0, &y0);
        sbv_screen(v, sbc_xy(tab()->c, w->pt[i]), &x1, &y1);
        if (sbv_band_meets(x0, y0, x1, y1, 0.5, q))
            return 1;
    }
    return 0;
}

static void a_stand(void *ud, float x, float y, float w, float h, const char *z, struct nk_color col)
{
    (void)col;
    if (sbx_apt_find(&eidw, SBX_PARKING, z, NULL) < 0)
        return;
    ++*(int *)ud;
    stands_on_way += way_through(nk_rect(x, y, w, h));
}

/* The way to a stand lies clear of the names of the others, and of the aircraft's labels as far as there is room; and hardly
 * one of them loses its label over that. */
static void test_way_clear(void)
{
    int i, k, names = 0, tags = 0, on = 0, lost = 0;
    size_t s;
    stands_on_way = 0;
    at_airport(&eidw, 1360, 860);
    evening(14, 0, 0);
    sim(NULL, "add i l j @401r a320");
    for (i = 0; i < desk_nac; i++)
        if (desk_ac[i].st == SBX_ST_PARKED)
            pick(desk_ac[i].callsign);
    for (i = 0, s = 0; s < eidw.ns; s++) {
        char z[60];
        int had[80];
        if (eidw.s[s].kind != SBX_PARKING || i++ % 4 != 0)
            continue;
        ctl_write(tab(), "taxi "); /* the banner and the names of stands are there already */
        sbc_look(tab()->c, eidw.s[s].pt[0], i % 3 == 0 ? 0.6 : 0.3);
        bn_wait(0.4);
        look_at_labels();
        for (k = 0; k < desk_nac && k < 80; k++)
            had[k] = label_of(desk_ac[k].session) != NULL;
        snprintf(z, sizeof z, "taxi @%s", eidw.s[s].name);
        ctl_write(tab(), z);
        bn_wait(0.4);
        if (tab()->planned != 1)
            continue;
        sbc_each_text(tab()->c, a_stand, &names);
        look_at_labels();
        for (k = 0; k < desk_nac && k < 80; k++) {
            const label *l = label_of(desk_ac[k].session);
            lost += had[k] && l == NULL;
            if (l != NULL) {
                tags++;
                on += way_through(l->r);
            }
        }
    }
    printf("names of stands: %d, %d on the way; labels: %d, %d on it, %d lost\n", names, stands_on_way, tags, on, lost);
    CHECK(names > 100 && stands_on_way == 0);
    CHECK(tags > 40 && on * 20 <= tags && lost * 20 <= tags);
    bn_close();
}

/* A list that hangs open takes the mouse everywhere, but the names on the map stay. */
static void test_list_open(void)
{
    size_t was;
    bn_text q;
    at_airport(&eidw, 1360, 860);
    evening(6, 2, 2);
    nobody();
    bn_chord(GK_INSERT, 0);
    bn_wait(0.6);
    was = sbc_stat(tab()->c).shown;
    CHECK(was > 15u);
    CHECK(bn_find(T(gui_sweatbox_add_count), 1, 0, &q));
    bn_click(q.r.x + 150.0f, q.r.y + 5.0f);
    bn_wait(0.4);
    CHECK(tab()->adding.list != 0);
    CHECK(sbc_stat(tab()->c).shown + 4u >= was);
    bn_close();
}

/* ---- exits ---------------------------------------------------------------------------------- */

static void no_or_yes(void *ctx, const char *line)
{
    (void)ctx;
    (void)line;
}

/* The rings are at the taxiways that the simulation takes, at no others. One that is just too near may have none (`missed`). */
static int missed, rings;
static void rings_are_right(const sbx_apt *a, const char *cs)
{
    sct_exit e[64];
    const v2_sbx_aircraft *it = desk_find(cs);
    char wind[24];
    size_t n;
    size_t i, k;
    sbx_sim_wind_text(desk_sim(), "", wind, sizeof wind);
    n = sct_exits(a, wind, it, e, 64);
    for (i = 0; i < a->ns; i++) {
        char z[60];
        int ring = 0, takes;
        if (a->s[i].kind != SBX_TAXIWAY || a->s[i].name[0] == '\0')
            continue;
        for (k = 0; k < n; k++)
            ring |= strcmp(a->s[e[k].surface].name, a->s[i].name) == 0;
        snprintf(z, sizeof z, "exit %s", a->s[i].name);
        takes = sbx_sim_command(desk_sim(), (uint32_t)(it->session - 1000u), z, no_or_yes, NULL) == 0;
        if (takes != ring)
            printf("%s, runway %s, %s: %s: %s, but %s\n", a->icao, it->runway, it->type, z, takes ? "taken" : "refused", ring ? "a ring" : "no ring");
        CHECK(takes || !ring);
        rings += ring;
        missed += takes && !ring;
    }
}

static void test_exits(void)
{
    static const char *const WIND[] = {"", "wind 270/20g28", "wind 160/12"};
    static const char *const TYPE[] = {"l j a320", "h j b77w", "s p c172", "l t at76", "l j b738", "h j a388", "s j c56x", "l t dh8d"};
    char z[60];
    sct_exit e[64];
    const v2_sbx_aircraft *a;
    bn_text q;
    size_t i, k, n;
    double x, y;
    int had, w, end;
    for (w = 3; w >= 0; w--) { /* in calm air, and at the airport in the wind too */
        const sbx_apt *apt = w == 3 ? &xxdb : &eidw;
        if (w < 3)
            bn_close();
        at_airport(apt, 1360, 860);
        if (w == 1 || w == 2)
            sim(NULL, WIND[w]);
        for (k = 0; k < apt->ns; k++)
            for (end = 0; end < 2 && apt->s[k].kind == SBX_RUNWAY; end++)
                for (i = 0; i < sizeof TYPE / sizeof TYPE[0]; i++) {
                    had = desk_nac;
                    snprintf(z, sizeof z, "add i %.3s %s 4 %s", TYPE[i], end ? apt->s[k].name2 : apt->s[k].name, TYPE[i] + 4);
                    sim(NULL, z);
                    CHECK(desk_nac == had + 1);
                    if (desk_nac == had + 1)
                        rings_are_right(apt, desk_ac[desk_nac - 1].callsign);
                    sim(desk_ac[desk_nac - 1].callsign, "del");
                }
    }
    printf("%d taxiways to leave a runway, and %d without a ring\n", rings, missed);
    CHECK(rings > 100 && missed * 20 < rings);
    sim(NULL, "add i l j 28r 3 a320");
    a = &desk_ac[0];
    pick(a->callsign);
    for (w = 0; w < 2; w++) { /* with the button, and written */
        ctl_write(tab(), "");
        nobody_near();
        if (w == 0)
            CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_exit_at))));
        else
            bn_type("exit ");
        bn_wait(2.0);
        CHECK(strcmp(tab()->line, "exit ") == 0 && ctl_map_mode(tab()) == MAP_EXIT);
        CHECK(!bn_find(T(gui_sweatbox_offer_taxiway), 1, 0, &q)); /* no list over them, */
        CHECK(!bn_sees("exit: ")); /* and no hint of the button that was clicked */
    }
    if (shots != NULL)
        sizes("exits", NULL, 0);
    sbc_fit_airport(tab()->c);
    bn_wait(0.6);
    {
        const clock_t from = clock();
        for (i = 0; i < 1000; i++)
            (void)sct_exits(&eidw, NULL, desk_find(a->callsign), e, 64);
        printf("the exits: %.3f ms\n", (double)(clock() - from) / CLOCKS_PER_SEC); /* of every frame while one is chosen */
    }
    n = sct_exits(&eidw, NULL, desk_find(a->callsign), e, 64);
    CHECK(n > 2u);
    for (i = 0; i < n; i++) { /* a click on a ring is that one */
        sbv_screen(sbc_view(tab()->c), sbc_xy(tab()->c, e[i].at), &x, &y);
        ctl_write(tab(), "exit ");
        click((float)x, (float)y, 0);
        snprintf(z, sizeof z, "exit %s%s", eidw.s[e[i].surface].name, e[i].both ? e[i].side < 0 ? " l" : " r" : "");
        for (k = 0; z[k] != '\0'; k++)
            z[k] = (char)(z[k] >= 'A' && z[k] <= 'Z' ? z[k] - 'A' + 'a' : z[k]);
        CHECK(strcmp(tab()->line, z) == 0);
        bn_wait(0.5);
    }
    ctl_write(tab(), "");
    bn_wait(0.3);
    bn_type("exit n"); /* with a letter there is a list, a short one */
    bn_wait(0.3);
    CHECK(bn_count(T(gui_sweatbox_offer_taxiway)) == 4);
    bn_close();
}

/* ---- what a frame costs ------------------------------------------------------------------ */

/* 200 aircraft at a large airport: at stands, on taxiways, in the air. Everything moves, as when the map is dragged. */
static void costs(void)
{
    static const double ACROSS[] = {30.0, 0.0, 0.8, 0.2};
    size_t i, k = 0;
    int n = 0, f;
    sbx_pt mid, at0;
    bn_open(1360, 860, 1.0f, "");
    bn_net(SBW_ONLINE, NULL);
    (void)sbx_apt_centre(&eidw, &mid);
    desk_scene(200);
    for (i = 0; i < eidw.ns && n < 160; i++) {
        const sbx_surface *s = &eidw.s[i];
        if ((s->kind == SBX_PARKING && n < 110) || (s->kind == SBX_TAXIWAY && k++ % 3u == 0)) {
            v2_sbx_aircraft *a = &desk_ac[n++];
            const sbx_pt p = s->pt[s->npt / 2u];
            a->lat_e7 = (int32_t)(p.lat * 1e7);
            a->lon_e7 = (int32_t)(p.lon * 1e7);
            a->alt_ft = 242;
            a->on_ground = 1;
            a->gs_kt = s->kind == SBX_TAXIWAY ? 12 : 0;
            a->st = (uint8_t)(s->kind == SBX_TAXIWAY ? SBX_ST_TAXI : SBX_ST_PARKED);
            a->vs_fpm = 0;
        }
    }
    for (f = 0; n < 200; n++, f++) {
        v2_sbx_aircraft *a = &desk_ac[n];
        const sbx_pt p = sbx_offset(mid, 9.0 * f, 3.0 + f * 0.25);
        a->lat_e7 = (int32_t)(p.lat * 1e7);
        a->lon_e7 = (int32_t)(p.lon * 1e7);
        a->alt_ft = 1500 + 100 * f;
        a->on_ground = 0;
        a->gs_kt = 180;
        a->st = SBX_ST_FLYING;
    }
    gw_copy(desk_session[0].icao, sizeof desk_session[0].icao, "EIDW");
    gw_copy(desk_session[0].airport, sizeof desk_session[0].airport, "EIDW");
    desk_airport(&eidw);
    desk_tell();
    bn_wait(1.0);
    CHECK(tab()->npose == 200);
    nobody();
    for (i = 0; i < sizeof ACROSS / sizeof ACROSS[0]; i++) {
        double nm, best = 1e9;
        int pass;
        if (ACROSS[i] > 0.0)
            sbc_look(tab()->c, ACROSS[i] < 1.0 ? along(&eidw, "F1", 0.5) : mid, ACROSS[i]);
        else
            sbc_fit_airport(tab()->c);
        bn_wait(0.5);
        nm = (double)(sbc_view(tab()->c)->w < sbc_view(tab()->c)->h ? sbc_view(tab()->c)->w : sbc_view(tab()->c)->h) /
             sbc_view(tab()->c)->ppf / SBV_FT_PER_NM;
        {
            sbv_xy o;
            o.x = sbc_view(tab()->c)->cx;
            o.y = sbc_view(tab()->c)->cy;
            at0 = sbc_pt(tab()->c, o);
        }
        for (pass = 0; pass < 5; pass++) { /* the best of five: others work on this computer too */
            sbx_pt at = at0;
            clock_t from = clock();
            for (f = 0; f < 60; f++) {
                at.lon = at0.lon + nm / 60.0 / 200.0 * f;
                sbc_look(tab()->c, at, nm);
                bn_frames(1);
                (void)bn_vertices();
            }
            {
                const double ms = 1000.0 * (double)(clock() - from) / CLOCKS_PER_SEC / 60.0;
                best = ms < best ? ms : best;
            }
        }
        printf("200 aircraft, %5.1f NM: %.2f ms a frame, %u vertices, %u labels of %u\n", nm, best, (unsigned)bn_vertices(),
               (unsigned)sbc_stat(tab()->c).shown, (unsigned)sbc_stat(tab()->c).labels);
        if (shots != NULL) {
            char z[600];
            snprintf(z, sizeof z, "%s/map-crowd-%d.png", shots, (int)i);
            (void)bn_shot(z);
        }
    }
    bn_close();
}

/* What is painted along the middle of a runway: from where to where, in feet from the end that the map looks at. */
typedef struct {
    sbx_pt end;
    double course;
    struct { double from, to; } v[80];
    int n;
} middle;

static void a_piece(void *ud, float x0, float y0, float x1, float y1, float width, struct nk_color col)
{
    middle *m = ud;
    const sbv_view *v = sbc_view(tab()->c);
    const sbv_xy e = sbc_xy(tab()->c, m->end), f = sbc_xy(tab()->c, sbx_offset(m->end, m->course, 1.0));
    const double d = hypot(f.x - e.x, f.y - e.y), ux = (f.x - e.x) / d, uy = (f.y - e.y) / d;
    double u[2], w[2], sx, sy;
    int i;
    sbv_screen(v, e, &sx, &sy);
    for (i = 0; i < 2; i++) {
        const double dx = ((double)(i ? x1 : x0) - sx) / v->ppf, dy = (sy - (double)(i ? y1 : y0)) / v->ppf;
        u[i] = dx * ux + dy * uy;
        w[i] = dx * uy - dy * ux;
    }
    if (width > 3.0f || col.a == 0 || fabs(w[0]) > 2.0 || fabs(w[1]) > 2.0 || fabs(u[1] - u[0]) < 5.0 || m->n == 80)
        return;
    m->v[m->n].from = fmin(u[0], u[1]);
    m->v[m->n++].to = fmax(u[0], u[1]);
}

/* The paint of a runway: nothing lies over its stripes and its number, and before a displaced threshold there are arrows alone, at even
 * distances. */
static void test_paint(void)
{
    static const struct { const char *name; int moved, letter; } END[] = {{"10L", 800, 1}, {"28R", 0, 1}, {"19", 0, 0}};
    const sbx_apt *a = desk_apt(1);
    int i, k;
    at_airport(a, 1400, 860);
    for (i = 0; i < 3; i++) {
        const double clear = END[i].moved + 210.0 + (END[i].letter ? 140.0 : 60.0); /* where its number ends */
        double first = 1e9;
        int arrows = 0, dashes = 0;
        sbx_runway r;
        middle m;
        memset(&m, 0, sizeof m);
        CHECK(sbx_apt_runway(a, END[i].name, &r) == 0);
        m.end = r.start;
        m.course = r.course;
        sbc_look(tab()->c, sbx_offset(r.start, r.course, 700.0 / 6076.12), 0.45);
        bn_wait(1.0);
        sbc_each_line(tab()->c, a_piece, &m);
        for (k = 0; k < m.n; k++) {
            const double from = m.v[k].from, to = m.v[k].to;
            if (from < -5.0 || from > 1500.0) /* of the taxiways about it, or half out of view */
                continue;
            CHECK(to < END[i].moved - 35.0 || from > clear + 35.0);
            CHECK(to - from > 100.0 && to - from < 140.0);
            arrows += to < END[i].moved;
            dashes += from > clear;
            first = from > clear ? fmin(first, from) : first;
        }
        CHECK(arrows == END[i].moved / 200 && dashes >= 2);
        CHECK(fabs(first - clear - 40.0) < 5.0);
        if (shots != NULL) {
            char z[600];
            snprintf(z, sizeof z, "%s/map-paint-%s.png", shots, END[i].name);
            (void)bn_shot(z);
        }
    }
    bn_close();
}

void the_map(const char *to)
{
    buf b;
    shots = to;
    CHECK(whole_file(FILES "EIDW.airport.json", &b));
    CHECK(sbx_airport_read(slice_make(b.p, b.len), &eidw, NULL, NULL) == 0);
    buf_free(&b);
    CHECK(nav_world_apt(&xxdb) == 0);
    test_labels();
    test_names();
    test_runway();
    test_paint();
    test_steady();
    test_corner();
    test_banner();
    test_crowd();
    test_right();
    test_lines_up();
    test_other();
    test_label_stays();
    test_other_way();
    test_other_air();
    test_nothing_under();
    test_list_open();
    test_way_clear();
    test_exits();
    dublin();
    by_procedures();
    costs();
    sbx_apt_free(&eidw);
    sbx_apt_free(&xxdb);
}
