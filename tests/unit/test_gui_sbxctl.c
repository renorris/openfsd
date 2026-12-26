/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab without a window (gui/sbxctl.h): the list, the actions, the
 * command line. */
#include <string.h>

#include "gui/sbxctl.h"
#include "gui/sbxroute.h"
#include "sweatbox/sim.h"
#include "text/gui.h"
#include "harness.h"
#include "suites.h"

static void ac(v2_sbx_aircraft *a, uint64_t id, const char *cs, int st)
{
    memset(a, 0, sizeof *a);
    a->session = id;
    memcpy(a->callsign, cs, strlen(cs));
    memcpy(a->type, "A320", 5);
    a->rules = 'I';
    a->st = (uint8_t)st;
    a->squawk = 2201;
    a->on_ground = st < SBX_ST_DEPARTING || st >= SBX_ST_LANDING;
}

static void order(const sct_list *l, char *out, size_t cap)
{
    size_t i, n = 0;
    for (i = 0; i < l->n && n + 3u < cap; i++) {
        out[n++] = l->row[i].ac.callsign[0];
        if (l->row[i].gone)
            out[n++] = '-';
        if (l->row[i].out)
            out[n++] = '?';
    }
    out[n] = '\0';
}

static void test_list(void)
{
    v2_sbx_aircraft a[5];
    sct_list l;
    char z[32];
    memset(&l, 0, sizeof l);
    ac(&a[0], 1, "CCC", SBX_ST_TAXI);
    ac(&a[1], 2, "AAA", SBX_ST_HOLD_SHORT);
    ac(&a[2], 3, "BBB", SBX_ST_FLYING);
    a[2].alt_ft = 3000;
    T_EQ_INT(sct_list_update(&l, a, 3, 0), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "ABC");
    /* held: a new one at the end, one that went stays in its place */
    ac(&a[1], 4, "ABA", SBX_ST_PARKED);
    T_EQ_INT(sct_list_update(&l, a, 3, 1), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "A-BCA");
    T_EQ_INT(sct_list_find(&l, 4), 3);
    T_EQ_INT(sct_list_update(&l, a, 3, 0), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "ABC");
    /* another order is what was asked for: at once */
    l.by = SCT_BY_ALT;
    l.down = 1;
    T_EQ_INT(sct_list_update(&l, a, 3, 1), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "BAC");
    memcpy(l.filter, "ground", 7);
    T_EQ_INT(sct_list_update(&l, a, 3, 1), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "AC");
    a[0].on_ground = 0; /* took off while the mouse is on the list */
    T_EQ_INT(sct_list_update(&l, a, 3, 1), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "AC?");
    T_EQ_INT(sct_list_update(&l, a, 3, 0), 0);
    order(&l, z, sizeof z);
    T_EQ_STR(z, "A");
    sct_list_free(&l);
    ac(&a[0], 1, "EIN12A", SBX_ST_HOLD_SHORT);
    T_ASSERT(sct_match(&a[0], ""));
    T_ASSERT(sct_match(&a[0], "wait ein"));
    T_ASSERT(sct_match(&a[0], "220 A32"));
    T_ASSERT(!sct_match(&a[0], "ein vfr"));
    T_EQ_INT(sct_waits(&a[0]), 2);
    a[0].cleared_takeoff = 1;
    T_EQ_INT(sct_waits(&a[0]), 0);
}

static const char *line_of(const v2_sbx_aircraft *a, const char *label, int *kind)
{
    static sct_action v[SCT_ACTIONS];
    size_t i, n = sct_actions(a, "28R", v, SCT_ACTIONS);
    for (i = 0; i < n; i++)
        if (strcmp(v[i].label, label) == 0) {
            *kind = v[i].kind;
            return v[i].line;
        }
    return "";
}

static void test_actions(void)
{
    v2_sbx_aircraft a;
    sct_action v[SCT_ACTIONS];
    int st, k = 0, helo;
    size_t i, j, n;
    char cross[sizeof v[0].label];
    ac(&a, 1, "EIN12A", SBX_ST_HOLD_SHORT);
    memcpy(a.runway, "28R", 4);
    memcpy(a.hold_short, "28R", 4);
    T_EQ_STR(line_of(&a, T(gui_sweatbox_action_line_up), &k), "pos");
    T_EQ_INT(k, SCT_FIRST);
    T_EQ_STR(line_of(&a, T(gui_sweatbox_action_take_off_left), &k), "ctomlt");
    memcpy(a.hold_short, "01", 3);
    (void)text_snprintf(cross, sizeof cross, T(gui_sweatbox_action_cross_runway), "01");
    T_EQ_STR(line_of(&a, cross, &k), "cross 01");
    T_EQ_STR(line_of(&a, T(gui_sweatbox_action_line_up), &k), "");
    a.st = SBX_ST_FLYING;
    T_EQ_STR(line_of(&a, T(gui_sweatbox_action_join_left_downwind), &k), "eld 28r");
    a.st = SBX_ST_DOWNWIND;
    a.landing = SBX_LAND_TOUCH_GO;
    T_EQ_INT(sct_landings(&a, v), 4);
    T_EQ_INT(v[1].kind, SCT_ON);
    /* in every state: no two alike, and every line is a command of the table */
    for (st = 1; st < SBX_ST_COUNT; st++)
        for (helo = 0; helo < 2; helo++) {
            a.st = (uint8_t)st;
            a.helo = (uint8_t)helo;
            a.cleared_takeoff = (uint8_t)helo;
            n = sct_actions(&a, "28R", v, SCT_ACTIONS);
            T_ASSERT(n > 0 && n < SCT_ACTIONS);
            for (i = 0; i < n; i++) {
                const sbx_cmd *c = sbx_cmd_find(v[i].line, strcspn(v[i].line, " "));
                size_t len = strlen(v[i].line);
                T_ASSERT(c != NULL && (c->flags & SBX_C_AIRCRAFT));
                T_ASSERT((v[i].line[len - 1u] == ' ') == (v[i].kind == SCT_ASK) || v[i].kind == SCT_FIRST);
                for (j = 0; j < i; j++)
                    T_ASSERT(strcmp(v[i].line, v[j].line) != 0 && strcmp(v[i].label, v[j].label) != 0);
            }
        }
}

static int offers(const sct_hint *h, const char *text)
{
    size_t i;
    for (i = 0; i < h->n; i++)
        if (strcmp(h->v[i].text, text) == 0)
            return 1;
    return 0;
}

static void hint_at(const char *line, const sct_names *x, sct_hint *h) { sct_complete(line, strlen(line), x, h); }

static int next_is(const sct_hint *h, const char *part)
{
    return h->cmd != NULL && h->p1 - h->p0 == strlen(part) && memcmp(h->cmd->params + h->p0, part, h->p1 - h->p0) == 0;
}

static void test_complete(void)
{
    sbx_apt a;
    sbxc_view v;
    v2_sbx_aircraft one[2];
    v2_sbx_file file[2];
    sct_names x;
    sct_hint h;
    char line[64];
    sbx_apt_init(&a);
    T_ASSERT(sbx_apt_add(&a, SBX_RUNWAY, "10L", "28R") != NULL);
    T_ASSERT(sbx_apt_add(&a, SBX_TAXIWAY, "K", "") != NULL);
    T_ASSERT(sbx_apt_add(&a, SBX_TAXIWAY, "K", "") != NULL);
    T_ASSERT(sbx_apt_add(&a, SBX_PARKING, "101", "") != NULL);
    memset(&v, 0, sizeof v);
    ac(&one[0], 1, "EIN12A", SBX_ST_PARKED);
    memcpy(one[0].on, "101", 4);
    ac(&one[1], 2, "RYR4CX", SBX_ST_PARKED);
    v.ac = one;
    v.nac = 2;
    memset(file, 0, sizeof file);
    file[0].kind = V2_SBX_F_SCENARIO;
    memcpy(file[0].name, "busy evening", 13);
    file[1].kind = V2_SBX_F_AIRPORT;
    memcpy(file[1].name, "EIZZ", 5);
    v.files = file;
    v.nfiles = 2;
    x.apt = &a;
    x.v = &v;
    x.mine = "";
    hint_at("", &x, &h);
    T_ASSERT(h.n == SCT_OFFERS && h.more > 50);
    hint_at("ta", &x, &h);
    T_EQ_INT(h.n, 1);
    T_EQ_STR(h.v[0].text, "taxi ");
    memcpy(line, "ta", 3);
    T_EQ_INT(sct_take(line, sizeof line, &h, 0), 5);
    T_EQ_STR(line, "taxi ");
    hint_at("cto", &x, &h); /* what is there exactly is first */
    T_EQ_STR(h.v[0].text, "cto ");
    T_ASSERT(offers(&h, "ctomlt"));
    hint_at("sto", &x, &h); /* another name for it */
    T_ASSERT(offers(&h, "stop"));
    hint_at("wat", &x, &h); /* sent by programs only */
    T_EQ_INT(h.n, 0);
    hint_at("ei", &x, &h);
    T_ASSERT(offers(&h, "EIN12A, "));
    hint_at("ein12a, po", &x, &h);
    T_EQ_STR(h.v[0].text, "pos");
    T_EQ_INT(h.from, 8);
    hint_at("taxi ", &x, &h);
    T_ASSERT(next_is(&h, "PATH"));
    T_ASSERT(offers(&h, "k ") && offers(&h, "28r ") && offers(&h, "hs "));
    T_EQ_INT(h.n, 4); /* k once, though it has two parts */
    hint_at("taxi k 28r hs ", &x, &h);
    T_ASSERT(next_is(&h, "POINTS"));
    hint_at("taxi k @1", &x, &h);
    T_ASSERT(offers(&h, "@101 "));
    T_EQ_STR(h.v[0].note, T(gui_sweatbox_offer_stand_taken));
    hint_at("p; in 30 cr", &x, &h);
    T_EQ_STR(h.v[0].text, "cross ");
    hint_at("spacing o", &x, &h);
    T_ASSERT(offers(&h, "on ") && offers(&h, "off "));
    hint_at("scenario busy e", &x, &h);
    T_EQ_INT(h.n, 1);
    memcpy(line, "scenario busy e", 16);
    T_ASSERT(sct_take(line, sizeof line, &h, 0) > 0);
    T_EQ_STR(line, "scenario busy evening");
    hint_at("rm airport ", &x, &h);
    T_EQ_INT(h.n, 1);
    T_EQ_STR(h.v[0].text, "EIZZ");
    hint_at("nosuch 1", &x, &h);
    T_ASSERT(h.unknown && h.cmd == NULL);
    /* add says where in three ways */
    hint_at("add i l ", &x, &h);
    T_ASSERT(next_is(&h, "p|t|j|h"));
    hint_at("add i l j ", &x, &h);
    T_ASSERT(next_is(&h, "RUNWAY"));
    T_ASSERT(offers(&h, "28r ") && offers(&h, "@"));
    hint_at("add i l j @101 ", &x, &h);
    T_ASSERT(next_is(&h, "TYPE"));
    hint_at("add i l j -120 8 ", &x, &h);
    T_ASSERT(next_is(&h, "ALTITUDE"));
    hint_at("add i l j 28r ", &x, &h);
    T_ASSERT(next_is(&h, "MILES|@STAND|-BEARING"));
    sbx_apt_free(&a);
}

static void test_split(void)
{
    const char *at = "ein12a, taxi k 28r; cto; ;RYR4CX, hold; p";
    char to[16] = "", cmd[128], err[400], want[400];
    T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), 1);
    T_EQ_STR(to, "EIN12A");
    T_EQ_STR(cmd, "taxi k 28r");
    T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), 1);
    T_EQ_STR(to, "EIN12A");
    T_EQ_STR(cmd, "cto");
    T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), 1);
    T_EQ_STR(to, "RYR4CX");
    T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), 1);
    T_EQ_STR(cmd, "p");
    T_ASSERT(!sct_for_aircraft(cmd));
    T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), 0);
    { /* one that does not fit is not left out without a word */
        static char big[V2_SBX_LINE_MAX + 40];
        memset(big, 'x', sizeof big - 1u);
        memcpy(big, "p; remarks ", 11);
        at = big;
        T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), 1);
        T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), -1);
        T_EQ_STR(err, T(gui_sweatbox_line_too_long));
        at = " ;; p";
        T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), 1);
    }
    to[0] = '\0';
    at = "in 30 cto";
    T_EQ_INT(sct_next(&at, to, cmd, sizeof cmd, err, sizeof err), -1);
    (void)text_snprintf(want, sizeof want, T(gui_sweatbox_line_for_aircraft), 2, "in");
    T_EQ_STR(err, want);
    T_ASSERT(sct_for_aircraft("in 30 cto") && !sct_for_aircraft("in 30 p") && !sct_for_aircraft("nosuch"));
}

/* Any line at any cursor: nothing is read outside it, and what is offered can be taken. */
static void test_any(void)
{
    static const char *const bits[] = {"taxi", " ", ";", ",", "in", "30", "add", "@", "-", "EIN12A", "hs", "say", "k", "rm", "\t", "airport"};
    uint32_t rnd = 7;
    sct_names x;
    sct_hint h;
    int i, k, bad = 0;
    memset(&x, 0, sizeof x);
    x.mine = "";
    for (i = 0; i < 20000; i++) {
        char z[128], t[256];
        size_t n = 0;
        z[0] = '\0';
        for (k = 0; k < 9; k++) {
            const char *b;
            rnd = rnd * 1664525u + 1013904223u;
            b = bits[(rnd >> 20) % (sizeof bits / sizeof bits[0])];
            memcpy(z + n, b, strlen(b) + 1u);
            n += strlen(b);
        }
        sct_complete(z, (rnd >> 8) % (n + 1u), &x, &h);
        bad += h.from > h.to || h.to > n;
        memcpy(t, z, n + 1u);
        if (h.n > 0)
            bad += sct_take(t, sizeof t, &h, h.n - 1u) == 0;
    }
    T_EQ_INT(bad, 0);
}

void suite_gui_sbxctl(void)
{
    T_CASE("sbxctl: list");
    test_list();
    T_CASE("sbxctl: actions");
    test_actions();
    T_CASE("sbxctl: completion");
    test_complete();
    T_CASE("sbxctl: lines");
    test_split();
    T_CASE("sbxctl: any line");
    test_any();
}

/* ---- taxi routes by clicking (gui/sbxroute.h) --------------------------------------------- */

static sbx_pt grid(double e, double n) /* feet from a place at Dublin */
{
    sbx_pt p;
    p.lat = 53.42 + n / 364567.0;
    p.lon = -6.27 + e / 217800.0;
    return p;
}

static void way(sbx_apt *a, sbx_kind kind, const char *name, const char *name2, const double *xy, size_t n)
{
    sbx_surface *s = sbx_apt_add(a, kind, name, name2);
    size_t i;
    for (i = 0; i < n; i++)
        T_EQ_INT(sbx_surface_insert(s, i, grid(xy[2u * i], xy[2u * i + 1u])), 0);
}

/* Three taxiways that meet in one place, as F, B and B4 do at Dublin. */
static void test_route_onto(void)
{
    static const double rw[] = {4200, 500, -4600, 500}, f[] = {0, -2000, 0, 0}, b[] = {-3000, 0, 0, 0, 4000, 0}, b7[] = {4000, 0, 4000, 500},
                        b4[] = {0, 0, -700, 500}, st[] = {200, -1000};
    sbx_apt a;
    sbr *g;
    sbr_route r;
    sbx_apt_init(&a);
    way(&a, SBX_RUNWAY, "28L", "10R", rw, 2);
    way(&a, SBX_TAXIWAY, "F", "", f, 2);
    way(&a, SBX_TAXIWAY, "B", "", b, 3);
    way(&a, SBX_TAXIWAY, "B7", "", b7, 2);
    way(&a, SBX_TAXIWAY, "B4", "", b4, 2);
    way(&a, SBX_PARKING, "200", "", st, 1);
    (void)sbx_apt_join(&a, -1);
    g = sbr_new(&a);
    T_ASSERT(g != NULL);
    sbr_begin(&r, grid(200, -1000), "200", "taxi ");
    T_EQ_INT(sbr_click(g, &r, 0, grid(4200, 500)), 0);
    T_EQ_STR(r.line, "taxi f b b7 28l"); /* all of the runway */
    sbr_undo(g, &r);
    T_EQ_INT(sbr_click(g, &r, 4, grid(-350, 250)), 0);
    T_EQ_STR(r.line, "taxi f b4");
    T_EQ_INT(sbr_click(g, &r, 0, grid(4200, 500)), 0);
    T_EQ_STR(r.line, "taxi f b4 28l");   /* onto it there, not onto B4 and back */
    sbr_undo(g, &r);
    T_EQ_INT(sbr_click(g, &r, 2, grid(3000, 0)), 0);
    T_EQ_STR(r.line, "taxi f b4 b");     /* on a taxiway that is what was clicked */
    sbr_free(g);
    sbx_apt_free(&a);
}

static void test_route(void)
{
    /*   09 ======+=========+====== 27      runway at 1000
     *            C    22   D               A at 0 from west to east, 04/22 across it
     *   A  ------+----x----+------+
     *   stand 7                   B (goes back to the runway's end)           */
    static const double rw[] = {0, 1000, 6000, 1000}, a1[] = {0, 0, 1000, 0, 2500, 0, 4000, 0, 6000, 0}, c1[] = {1000, 0, 1000, 1000},
                        d1[] = {4000, 0, 4000, 1000}, b1[] = {6000, 0, 6000, 1000}, x1[] = {2500, -900, 2500, 900}, st[] = {100, -300};
    sbx_apt a;
    sbr *g;
    sbr_route r;
    sbr_cross cr[4];
    sbx_pt line[2];
    int i;
    sbx_apt_init(&a);
    way(&a, SBX_RUNWAY, "09", "27", rw, 2);
    way(&a, SBX_TAXIWAY, "A", "", a1, 5);
    way(&a, SBX_TAXIWAY, "C", "", c1, 2);
    way(&a, SBX_TAXIWAY, "D", "", d1, 2);
    way(&a, SBX_TAXIWAY, "B", "", b1, 2);
    way(&a, SBX_RUNWAY, "04", "22", x1, 2);
    way(&a, SBX_PARKING, "7", "", st, 1);
    (void)sbx_apt_join(&a, -1);
    g = sbr_new(&a);
    T_ASSERT(g != NULL);
    sbr_begin(&r, grid(100, -300), "7", "taxi ");
    T_EQ_INT(sbr_click(g, &r, 0, grid(5000, 1000)), 0); /* nearer to 27's end: all of the runway */
    T_EQ_STR(r.line, "taxi a b 27");
    T_EQ_INT(sbr_click(g, &r, 0, grid(500, 1000)), 0);  /* there after all */
    T_EQ_STR(r.line, "taxi a c 09");
    T_EQ_INT(sbr_click(g, &r, 3, grid(4000, 500)), 0);  /* a taxiway after a runway: that is not where it goes */
    T_EQ_STR(r.line, "taxi a d");
    T_EQ_INT(sbr_click(g, &r, 0, grid(5000, 1000)), 0);
    T_EQ_STR(r.line, "taxi a d 27");
    T_EQ_INT(sbr_hold(g, &r, "22"), 0);
    T_EQ_STR(r.line, "taxi a d 27 hs 22");
    T_EQ_INT(sbr_hold(g, &r, "04"), 0);                 /* the same runway */
    T_EQ_STR(r.line, "taxi a d 27");
    sbr_undo(g, &r);
    T_EQ_STR(r.line, "taxi a d");
    sbr_undo(g, &r);
    T_EQ_STR(r.line, "taxi ");
    /* arrivals: from the runway's exit to the stand */
    sbr_begin(&r, grid(1000, 700), "C", "taxi ");
    T_EQ_INT(sbr_click(g, &r, 6, grid(100, -300)), 0);
    T_EQ_STR(r.line, "taxi c a @7");
    /* going on from what was written */
    sbr_begin(&r, grid(100, -300), "7", "taxi A hs 04");
    T_EQ_INT(sbr_click(g, &r, 0, grid(5900, 1000)), 0);
    T_EQ_STR(r.line, "taxi A b 27 hs 04");
    sbr_begin(&r, grid(100, -300), "7", "taxi a 27");
    T_EQ_INT(sbr_click(g, &r, 6, grid(100, -300)), 0);
    T_EQ_STR(r.line, "taxi a @7");
    T_EQ_INT(sbr_click(g, &r, 99, grid(0, 0)), -1);
    T_EQ_STR(r.line, "taxi a @7");
    /* points beside the taxiways, and on from there */
    sbr_begin(&r, grid(100, -300), "7", "taxi ");
    T_EQ_INT(sbr_click(g, &r, SBR_POINT, grid(700, 400)), 0);
    T_ASSERT(sbr_is_point(r.line + 5, strlen(r.line) - 5u, &line[0]));
    T_ASSERT(sbx_dist_ft(line[0], grid(700, 400)) < 3.0);
    T_EQ_INT(sbr_click(g, &r, SBR_POINT, grid(900, 600)), 0);
    T_EQ_INT(sbr_click(g, &r, 0, grid(500, 1000)), 0); /* C is where the last point is, A was not on the way */
    T_ASSERT(strlen(r.line) > 9 && strcmp(r.line + strlen(r.line) - 5u, " c 09") == 0 && strstr(r.line, " a ") == NULL);
    sbr_undo(g, &r);
    sbr_undo(g, &r);
    T_ASSERT(sbr_is_point(r.line + 5, strlen(r.line) - 5u, &line[1]) && sbx_dist_ft(line[0], line[1]) < 1.0);
    sbr_undo(g, &r);
    T_EQ_STR(r.line, "taxi ");
    sbr_begin(&r, grid(100, -300), "7", r.line);
    for (i = 0; i < 200 && sbr_click(g, &r, SBR_POINT, grid(100 + i, 400)) == 0; i++) {}
    T_ASSERT(i > 10 && i < 100); /* no longer than a command can be */
    T_ASSERT(strlen(r.line) <= SBX_LINE_MAX);
    T_ASSERT(!sbr_is_point("a", 1, &line[0]) && !sbr_is_point("28L", 3, &line[0]) && !sbr_is_point("53.4/", 5, &line[0]) &&
             !sbr_is_point("95.1/-6.2", 9, &line[0]) && sbr_is_point("-53.4/+6.2", 10, &line[0]) == sbr_is_point("-53.4/6.2", 9, &line[0]));
    line[0] = grid(0, 0);
    line[1] = grid(6000, 1);
    T_EQ_INT(sbr_crossings(&a, line, 2, "27", cr, 4), 1);
    T_EQ_STR(cr[0].name, "04");
    T_EQ_INT(sbr_crossings(&a, line, 2, "22", cr, 4), 0);
    sbr_free(g);
    sbx_apt_free(&a);
}

void suite_gui_sbxroute(void)
{
    T_CASE("sbxroute: clicks");
    test_route();
    test_route_onto();
}
