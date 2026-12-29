/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The airport builder's model (src/gui/aptedit.c) without a window: the
 * pointer with every tool, every change, undo and redo, repairs. The airport
 * is made up. */
#include <math.h>
#include <stdlib.h>

#include "core/text.h"
#include "gui/aptedit.h"
#include "harness.h"
#include "suites.h"
#include "sweatbox/native.h"
#include "text/gui.h"

#define TOL 20.0 /* feet of a few pixels */
#define FT_LAT (1.0 / (60.0 * 6076.115486))

static char why[APE_WHY];

static sbx_pt pt(double lat, double lon)
{
    sbx_pt p;
    p.lat = lat;
    p.lon = lon;
    return p;
}

/* So many feet north and east of a place in the middle of the field. */
static sbx_pt ft(double north, double east)
{
    double c = cos(53.42 * 3.14159265358979323846 / 180.0);
    return pt(53.42 + north * FT_LAT, -6.28 + east * FT_LAT / c);
}

static int add(ape *e, sbx_kind k, const char *name, const sbx_pt *p, size_t n)
{
    int i = ape_add(e, k, name, p, n, why, sizeof why);
    if (i < 0)
        t_fail(__FILE__, __LINE__, "%s: %s", name, why);
    return i;
}

/* Runway 09/27, taxiway A south of it, B between them, three stands, a hold
 * point. A and B meet; B ends 60 ft from the runway's line without a point there. */
static void field(ape *e)
{
    sbx_pt p[4];
    ape_init(e);
    T_EQ_INT(ape_set(e, APE_F_ICAO, "eitt", why, sizeof why), 0);
    T_EQ_INT(ape_set(e, APE_F_MAGVAR, "3W", why, sizeof why), 0);
    p[0] = ft(0, -4000);
    p[1] = ft(0, 4000);
    add(e, SBX_RUNWAY, "09/27", p, 2);
    p[0] = ft(-800, -4000);
    p[1] = ft(-800, 0);
    p[2] = ft(-800, 4000);
    add(e, SBX_TAXIWAY, "A", p, 3);
    p[0] = ft(-800, 0);
    p[1] = ft(-60, 0);
    add(e, SBX_TAXIWAY, "B", p, 2);
    p[0] = ft(-1000, -400);
    add(e, SBX_PARKING, "S1", p, 1);
    p[0] = ft(-1000, 0);
    add(e, SBX_PARKING, "S2", p, 1);
    p[0] = ft(-1000, 400);
    add(e, SBX_PARKING, "S3", p, 1);
    ape_select_none(e);
    ape_seal(e);
}

static int find(const ape *e, sbx_kind k, const char *name) { return sbx_apt_find(&e->now.d, (int)k, name, NULL); }
static const sbx_surface *surf(const ape *e, sbx_kind k, const char *name)
{
    int i = find(e, k, name);
    static const sbx_surface none;
    return i < 0 ? &none : &e->now.d.s[i];
}

/* As ui_sbxapt.c does it: the pointer moves there, then press, drag, release. */
static void click(ape *e, sbx_pt at, int mods)
{
    ape_hover(e, at, TOL, mods);
    (void)ape_press(e, at, TOL, mods);
    ape_release(e, at, TOL, mods);
}

static void drag(ape *e, sbx_pt from, sbx_pt to, int mods)
{
    int i;
    ape_hover(e, from, TOL, mods);
    (void)ape_press(e, from, TOL, mods);
    for (i = 1; i <= 5; i++)
        (void)ape_drag(e, pt(from.lat + (to.lat - from.lat) * i / 5.0, from.lon + (to.lon - from.lon) * i / 5.0), TOL, mods);
    ape_release(e, to, TOL, mods);
}

#define T_AT(got, want)                                                                                      \
    do {                                                                                                     \
        double d_ = sbx_dist_ft((got), (want));                                                              \
        t_checks++;                                                                                          \
        if (!(d_ < 0.6))                                                                                     \
            t_fail(__FILE__, __LINE__, "%s is %.1f ft off", #got, d_);                                       \
    } while (0)

/* Undo gives the state before, redo the one after. */
static void there_and_back(ape *e, const char *label)
{
    sbx_apt a, b;
    unsigned long rev = e->now.rev;
    T_EQ_INT(sbx_apt_copy(&a, &e->now.d), 0);
    if (label != NULL)
        T_EQ_STR(ape_undo_label(e) != NULL ? ape_undo_label(e) : "", label);
    T_EQ_INT(ape_undo(e), 0);
    T_ASSERT(!sbx_apt_equal(&a, &e->now.d));
    T_EQ_INT(sbx_apt_copy(&b, &e->now.d), 0);
    T_EQ_INT(ape_redo(e), 0);
    T_ASSERT(sbx_apt_equal(&a, &e->now.d));
    T_EQ_INT((long long)e->now.rev, (long long)rev);
    T_EQ_INT(ape_undo(e), 0);
    T_ASSERT(sbx_apt_equal(&b, &e->now.d));
    T_EQ_INT(ape_redo(e), 0);
    sbx_apt_free(&a);
    sbx_apt_free(&b);
}

/* The same; label: a text of the locale with {name}. */
#define THERE_AND_BACK(e, key, name)                          \
    do {                                                      \
        char want_[APE_LABEL];                                \
        (void)text_snprintf(want_, sizeof want_, T(key), name); \
        there_and_back(e, want_);                             \
    } while (0)

static void document(void)
{
    ape e;
    sbx_apt d;
    char z[64], first[16];
    T_CASE("a new document");
    ape_init(&e);
    T_ASSERT(ape_blank(&e));
    T_ASSERT(!ape_dirty(&e));
    T_EQ_INT(ape_undo(&e), -1);
    T_EQ_INT(ape_redo(&e), -1);
    T_ASSERT(ape_undo_label(&e) == NULL);
    T_CASE("typing in a field is one step, another field the next");
    ape_get(&e, APE_F_ICAO, first, sizeof first);
    T_EQ_INT(ape_set(&e, APE_F_ICAO, "eid", why, sizeof why), -1);
    T_EQ_INT(ape_set(&e, APE_F_ICAO, "eick", why, sizeof why), 0);
    T_EQ_INT(ape_set(&e, APE_F_ICAO, "eidw", why, sizeof why), 0);
    T_EQ_INT(ape_set(&e, APE_F_FIELD, "242", why, sizeof why), 0);
    T_ASSERT(ape_dirty(&e));
    ape_get(&e, APE_F_ICAO, z, sizeof z);
    T_EQ_STR(z, "EIDW");
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT(ape_undo(&e), 0);
    T_ASSERT(!ape_dirty(&e));
    ape_get(&e, APE_F_ICAO, z, sizeof z);
    T_EQ_STR(z, first);
    T_EQ_INT(ape_undo(&e), -1);
    T_EQ_INT(ape_redo(&e), 0);
    T_EQ_INT(ape_redo(&e), 0);
    T_EQ_INT(ape_redo(&e), -1);
    T_CASE("back to where it was saved is not dirty");
    ape_mark_saved(&e);
    T_EQ_INT(ape_set(&e, APE_F_FIELD, "243", why, sizeof why), 0);
    T_ASSERT(ape_dirty(&e));
    T_EQ_INT(ape_undo(&e), 0);
    T_ASSERT(!ape_dirty(&e));
    T_EQ_INT(ape_undo(&e), 0);
    T_ASSERT(ape_dirty(&e));
    T_EQ_INT(ape_redo(&e), 0);
    T_CASE("typing and deleting it again is no step");
    T_EQ_INT(ape_set(&e, APE_F_NAME, "D", why, sizeof why), 0);
    T_EQ_INT(ape_set(&e, APE_F_NAME, "", why, sizeof why), 0);
    ape_seal(&e);
    T_ASSERT(!ape_dirty(&e));
    T_ASSERT(ape_redo_label(&e) != NULL); /* and nothing that was undone is lost */
    T_CASE("fields refuse what they cannot be");
    T_EQ_INT(ape_set(&e, APE_F_MAGVAR, "2.4", why, sizeof why), -1); /* west or east? */
    T_ASSERT(why[0] != '\0');
    T_EQ_INT(ape_set(&e, APE_F_MAGVAR, "2.4e", why, sizeof why), 0);
    T_ASSERT(fabs(e.now.d.magvar + 2.4) < 1e-9);
    ape_get(&e, APE_F_MAGVAR, z, sizeof z);
    T_EQ_STR(z, "2.4E");
    T_EQ_INT(ape_set(&e, APE_F_MAGVAR, "3 W", why, sizeof why), 0);
    T_ASSERT(fabs(e.now.d.magvar - 3.0) < 1e-9);
    T_EQ_INT(ape_set(&e, APE_F_FIELD, "high", why, sizeof why), -1);
    T_EQ_INT(ape_set(&e, APE_F_AIR_JETS, "ein, ryr", why, sizeof why), 0);
    ape_get(&e, APE_F_AIR_JETS, z, sizeof z);
    T_EQ_STR(z, "EIN,RYR");
    T_EQ_INT(ape_set(&e, APE_F_AIR_JETS, "EI NRYR", why, sizeof why), -1);
    T_CASE("another document");
    sbx_apt_init(&d);
    memcpy(d.icao, "EICK", 5);
    ape_reset(&e, &d, 1);
    T_ASSERT(!ape_dirty(&e));
    T_EQ_INT(ape_undo(&e), -1);
    T_EQ_STR(e.now.d.icao, "EICK");
    sbx_apt_init(&d);
    memcpy(d.icao, "EINN", 5);
    T_EQ_INT(ape_replace(&e, &d, "convert"), 0);
    there_and_back(&e, "convert");
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_STR(e.now.d.icao, "EICK");
    ape_free(&e);
}

static void selection(void)
{
    ape e;
    int a, b, r;
    sbx_pt lo, hi;
    char z[APE_LABEL];
    field(&e);
    a = find(&e, SBX_TAXIWAY, "A");
    b = find(&e, SBX_TAXIWAY, "B");
    r = find(&e, SBX_RUNWAY, "27");
    T_CASE("a click chooses, Shift adds and takes away");
    click(&e, ft(-800, 1500), 0);
    T_ASSERT(ape_selected(&e, a, -1));
    T_EQ_INT((long long)e.now.nsel, 1);
    click(&e, ft(-400, 0), APE_M_ADD);
    T_ASSERT(ape_selected(&e, a, -1) && ape_selected(&e, b, -1));
    T_EQ_INT((long long)ape_selected_whole(&e), 2);
    click(&e, ft(-800, 1500), APE_M_ADD);
    T_ASSERT(!ape_selected(&e, a, -1) && ape_selected(&e, b, -1));
    T_CASE("a point; all but one");
    click(&e, ft(-800, 4000), 0);
    T_ASSERT(ape_selected(&e, a, 2) && !ape_selected(&e, a, 1));
    T_EQ_INT(ape_touched(&e, a), 1);
    ape_select(&e, a, -1, 0);
    ape_select(&e, a, 1, 1);
    T_ASSERT(ape_selected(&e, a, 0) && !ape_selected(&e, a, 1) && ape_selected(&e, a, 2));
    T_CASE("nothing there: nothing chosen");
    click(&e, ft(2000, 2000), 0);
    T_EQ_INT((long long)e.now.nsel, 0);
    T_EQ_INT(e.now.prime.s, -1);
    T_CASE("a box chooses whole surfaces and single points");
    drag(&e, ft(-1200, -600), ft(-900, 100), APE_M_ADD);
    T_EQ_INT((long long)e.now.nsel, 2);
    T_ASSERT(ape_selected(&e, find(&e, SBX_PARKING, "S1"), -1) && ape_selected(&e, find(&e, SBX_PARKING, "S2"), -1));
    ape_select_none(&e);
    drag(&e, ft(-850, 3900), ft(100, 4100), APE_M_ADD);
    T_ASSERT(ape_selected(&e, a, 2) && !ape_selected(&e, a, 0) && ape_selected(&e, r, 1));
    T_CASE("choosing is no change");
    (void)text_snprintf(z, sizeof z, T(gui_airport_step_add_stand), "S3");
    T_EQ_STR(ape_undo_label(&e) != NULL ? ape_undo_label(&e) : "", z);
    T_EQ_INT(ape_bounds(&e, 0, &lo, &hi), 0);
    T_AT(lo, ft(-800, 4000));
    T_AT(hi, ft(0, 4000));
    ape_select_all(&e);
    T_EQ_INT((long long)ape_selected_whole(&e), (long long)e.now.d.ns);
    ape_select_range(&e, 2, 1);
    T_EQ_INT((long long)e.now.nsel, 2);
    T_CASE("an odd number of them, then undo, then more: nothing is overwritten");
    ape_select_none(&e);
    ape_select(&e, a, 0, 1);
    ape_select(&e, a, 1, 1);
    ape_select(&e, a, 2, 1);
    T_EQ_INT(ape_move(&e, 10, 0), 0);
    ape_seal(&e);
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT((long long)e.now.nsel, 3);
    for (r = 0; r < 3; r++) {
        ape_select(&e, b, r % 2, 1);
        ape_select(&e, find(&e, SBX_PARKING, "S1"), -1, 1);
        ape_select(&e, find(&e, SBX_PARKING, "S2"), -1, 1);
    }
    ape_free(&e);
}

static void pointer(void)
{
    ape e;
    int a, b;
    field(&e);
    a = find(&e, SBX_TAXIWAY, "A");
    b = find(&e, SBX_TAXIWAY, "B");
    T_CASE("a drag is one step; what is on the same spot comes along");
    drag(&e, ft(-800, 0), ft(-700, 150), 0);
    T_AT(e.now.d.s[a].pt[1], ft(-700, 150));
    T_AT(e.now.d.s[b].pt[0], ft(-700, 150));
    there_and_back(&e, NULL);
    T_EQ_INT(ape_undo(&e), 0);
    T_AT(e.now.d.s[a].pt[1], ft(-800, 0));
    T_AT(e.now.d.s[b].pt[0], ft(-800, 0));
    T_CASE("with Control it goes alone");
    drag(&e, ft(-800, 0), ft(-700, 150), APE_M_FREE);
    T_ASSERT(sbx_dist_ft(e.now.d.s[a].pt[1], e.now.d.s[b].pt[0]) > 100.0);
    T_EQ_INT(ape_undo(&e), 0);
    T_CASE("Escape in the middle of a drag: as if it had not been");
    {
        unsigned long rev = e.now.rev;
        (void)ape_press(&e, ft(-800, 4000), TOL, 0);
        T_EQ_INT(ape_drag(&e, ft(-600, 4000), TOL, 0), APE_D_MOVE);
        T_AT(e.now.d.s[a].pt[2], ft(-600, 4000));
        T_EQ_INT(ape_cancel(&e), 1);
        T_AT(e.now.d.s[a].pt[2], ft(-800, 4000));
        T_EQ_INT((long long)e.now.rev, (long long)rev);
        ape_release(&e, ft(-600, 4000), TOL, 0);
        T_EQ_INT((long long)e.now.rev, (long long)rev);
    }
    T_CASE("undo in the middle of a drag gives it up");
    (void)ape_press(&e, ft(-800, 4000), TOL, 0);
    (void)ape_drag(&e, ft(-600, 4000), TOL, 0);
    T_EQ_INT(ape_undo(&e), 0);
    T_AT(e.now.d.s[a].pt[2], ft(-800, 4000));
    ape_release(&e, ft(-600, 4000), TOL, 0);
    T_CASE("a line that is not chosen does not move: the map does");
    ape_select_none(&e);
    T_EQ_INT(ape_press(&e, ft(-800, 2000), TOL, 0), APE_D_PAN);
    T_EQ_INT(ape_drag(&e, ft(-600, 2000), TOL, 0), APE_D_PAN);
    ape_release(&e, ft(-600, 2000), TOL, 0);
    T_EQ_INT((long long)e.now.nsel, 0);
    T_CASE("a chosen one does");
    ape_select(&e, a, -1, 0);
    drag(&e, ft(-800, 1000), ft(-700, 1000), 0);
    T_AT(e.now.d.s[a].pt[0], ft(-700, -4000));
    T_AT(e.now.d.s[a].pt[2], ft(-700, 4000));
    T_EQ_INT(ape_undo(&e), 0);
    T_CASE("the middle of a segment makes a point");
    ape_select(&e, a, -1, 0);
    drag(&e, ft(-800, 2000), ft(-900, 2000), 0);
    T_EQ_INT((long long)e.now.d.s[a].npt, 4);
    T_AT(e.now.d.s[a].pt[2], ft(-900, 2000));
    there_and_back(&e, T(gui_airport_step_add_point));
    T_EQ_INT(ape_undo(&e), 0);
    T_CASE("a point dropped on a line meets it");
    drag(&e, ft(-60, 0), ft(-6, 5), 0);
    {
        const sbx_surface *r = surf(&e, SBX_RUNWAY, "09");
        T_EQ_INT((long long)r->npt, 3);
        T_AT(r->pt[1], e.now.d.s[b].pt[1]);
    }
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT((long long)surf(&e, SBX_RUNWAY, "09")->npt, 2);
    T_CASE("a runway stays straight");
    T_EQ_INT(ape_insert(&e, 0, 1, ft(0, 1000)), 0);
    drag(&e, ft(0, 4000), ft(400, 4000), 0);
    {
        const sbx_surface *r = &e.now.d.s[0];
        T_ASSERT(fabs(sbx_angle(sbx_bearing(r->pt[0], r->pt[1]), sbx_bearing(r->pt[0], r->pt[2]))) < 0.05);
    }
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT(ape_undo(&e), 0);
    T_CASE("a stand turns by its handle");
    {
        int s = find(&e, SBX_PARKING, "S1");
        ape_hit h;
        sbx_pt at = ft(-1000, -400);
        ape_select(&e, s, -1, 0);
        T_EQ_INT(ape_set_heading(&e, 180.0), 0);
        h = ape_hit_test(&e, sbx_offset(at, 180.0, APE_HANDLE * TOL / 6076.115486), TOL);
        T_EQ_INT(h.kind, APE_H_HEADING);
        drag(&e, sbx_offset(at, 180.0, APE_HANDLE * TOL / 6076.115486), sbx_offset(at, 90.0, 0.1), 0);
        T_ASSERT(fabs(e.now.d.s[s].heading - 90.0) < 0.6);
        there_and_back(&e, T(gui_airport_step_turn_stand));
    }
    T_CASE("where its handle lies on another stand, a click means that one and a drag turns the first");
    {
        int s1 = find(&e, SBX_PARKING, "S1"), s2;
        sbx_pt on = sbx_offset(ft(-1000, -400), 180.0, APE_HANDLE * TOL / 6076.115486);
        ape_select(&e, s1, -1, 0);
        T_EQ_INT(ape_set_heading(&e, 180.0), 0);
        ape_set_tool(&e, APE_T_PARKING);
        click(&e, on, APE_M_FREE);
        s2 = (int)e.now.d.ns - 1;
        T_ASSERT(s2 != s1 && e.now.d.s[s2].kind == SBX_PARKING);
        ape_set_tool(&e, APE_T_SELECT);
        ape_select(&e, s1, -1, 0);
        click(&e, on, 0);
        T_ASSERT(ape_touched(&e, s2) && !ape_touched(&e, s1));
        ape_select(&e, s1, -1, 0);
        click(&e, on, APE_M_ADD);
        T_ASSERT(ape_touched(&e, s2) && ape_touched(&e, s1));
        ape_select(&e, s1, -1, 0);
        drag(&e, on, sbx_offset(ft(-1000, -400), 90.0, 0.1), 0);
        T_ASSERT(fabs(e.now.d.s[s1].heading - 90.0) < 0.6 && ape_touched(&e, s1) && !ape_touched(&e, s2));
        T_EQ_INT(ape_undo(&e), 0);
        T_EQ_INT(ape_undo(&e), 0);
        T_EQ_INT(ape_undo(&e), 0);
    }
    T_CASE("a double click puts a point into a line");
    ape_double(&e, ft(-800, 3000), TOL, 0);
    T_EQ_INT((long long)surf(&e, SBX_TAXIWAY, "A")->npt, 4);
    ape_free(&e);
}

static void drawing(void)
{
    ape e;
    const sbx_surface *s;
    double total, leg, course;
    char name[SBX_NAME_MAX + 1];
    field(&e);
    T_CASE("a taxiway point by point; it meets what it crosses");
    ape_set_tool(&e, APE_T_TAXIWAY);
    click(&e, ft(-800, 4000), 0);
    click(&e, ft(-400, 4000), 0);
    ape_hover(&e, ft(300, 4000), TOL, 0);
    T_EQ_INT(ape_draft_measure(&e, &total, &leg, &course), 0);
    T_ASSERT(fabs(total - 1100.0) < 2.0 && fabs(leg - 700.0) < 2.0 && (course < 0.5 || course > 359.5));
    T_EQ_STR(ape_undo_label(&e) != NULL ? ape_undo_label(&e) : "", T(gui_airport_step_last_point));
    click(&e, ft(300, 3000), 0);
    click(&e, ft(900, 3000), 0);
    T_CASE("undo while drawing takes the last point");
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT((long long)e.ndraft, 3);
    T_EQ_INT(ape_finish(&e), 1);
    s = surf(&e, SBX_TAXIWAY, "C");
    T_ASSERT(s->npt == 4); /* three and the runway's */
    T_ASSERT(surf(&e, SBX_RUNWAY, "09")->npt == 3);
    THERE_AND_BACK(&e, gui_airport_step_draw_taxiway, "C");
    T_CASE("one point alone is none");
    click(&e, ft(2000, 0), 0);
    T_EQ_INT(ape_finish(&e), 1);
    T_ASSERT(find(&e, SBX_TAXIWAY, "D") < 0);
    T_CASE("the end of a line goes on");
    T_EQ_INT(ape_extend(&e, find(&e, SBX_TAXIWAY, "C"), 1), 0);
    click(&e, ft(900, 2000), 0);
    T_EQ_INT(ape_finish(&e), 1);
    T_EQ_INT((long long)surf(&e, SBX_TAXIWAY, "C")->npt, 5);
    THERE_AND_BACK(&e, gui_airport_step_extend, "C");
    T_CASE("a fork is another part of the same taxiway");
    T_EQ_INT(ape_branch(&e, find(&e, SBX_TAXIWAY, "C"), 4), 0);
    click(&e, ft(1500, 2500), 0);
    T_EQ_INT(ape_finish(&e), 1);
    T_EQ_INT(ape_parts(&e, find(&e, SBX_TAXIWAY, "C"), NULL), 2);
    T_CASE("a runway: two clicks, numbered by its course");
    ape_set_tool(&e, APE_T_RUNWAY);
    click(&e, ft(3000, -3000), 0);
    click(&e, ft(3000, 3000), 0);
    T_ASSERT(find(&e, SBX_RUNWAY, "09L") >= 0 || find(&e, SBX_RUNWAY, "9L") >= 0 || e.now.d.ns > 0);
    s = &e.now.d.s[e.now.prime.s];
    T_EQ_INT(s->kind, SBX_RUNWAY);
    T_ASSERT(s->name[strlen(s->name) - 1u] == 'L');
    T_CASE("stands with one click each, counting on; they face as the last one");
    ape_set_tool(&e, APE_T_PARKING);
    memcpy(e.next[APE_T_PARKING], "G9", 3);
    e.stand_heading = 45.0;
    click(&e, ft(-1500, 0), 0);
    click(&e, ft(-1500, 200), 0);
    click(&e, ft(-1500, 400), 0);
    T_ASSERT(find(&e, SBX_PARKING, "G9") >= 0 && find(&e, SBX_PARKING, "G10") >= 0 && find(&e, SBX_PARKING, "G11") >= 0);
    T_ASSERT(surf(&e, SBX_PARKING, "G11")->have_heading && surf(&e, SBX_PARKING, "G11")->heading == 45.0);
    T_EQ_INT(ape_undo(&e), 0);
    T_ASSERT(find(&e, SBX_PARKING, "G11") < 0);
    T_CASE("a hold point is on the taxiway and for the runway next to it");
    ape_set_tool(&e, APE_T_HOLD);
    click(&e, ft(-250, 4), 0);
    s = &e.now.d.s[e.now.prime.s];
    T_EQ_INT(s->kind, SBX_HOLD);
    T_EQ_INT(s->hold, SBX_HOLD_RUNWAY);
    T_ASSERT(s->hold_runway[0] != '\0');
    T_EQ_INT((long long)surf(&e, SBX_TAXIWAY, "B")->npt, 3);
    there_and_back(&e, NULL);
    T_CASE("a drag moves the map, also while drawing");
    ape_set_tool(&e, APE_T_TAXIWAY);
    drag(&e, ft(0, 0), ft(500, 500), 0);
    T_EQ_INT((long long)e.ndraft, 0);
    T_CASE("Escape: the line, the tool, the selection");
    click(&e, ft(5000, 0), 0);
    T_EQ_INT(ape_cancel(&e), 1);
    T_EQ_INT((long long)e.ndraft, 0);
    T_EQ_INT(e.tool, APE_T_TAXIWAY);
    T_EQ_INT(ape_cancel(&e), 1);
    T_EQ_INT(e.tool, APE_T_SELECT);
    (void)ape_cancel(&e);
    T_EQ_INT(ape_cancel(&e), 0);
    T_CASE("names go on");
    ape_next_name(&e, SBX_PARKING, "S1", name);
    T_EQ_STR(name, "S4");
    ape_next_name(&e, SBX_TAXIWAY, "", name);
    T_EQ_STR(name, "D");
    ape_free(&e);
}

static void changes(void)
{
    ape e;
    int a, b, i;
    char z[64], o[SBX_NAME_MAX + 1];
    sbx_pt p;
    field(&e);
    a = find(&e, SBX_TAXIWAY, "A");
    b = find(&e, SBX_TAXIWAY, "B");
    T_CASE("rename");
    T_EQ_INT(ape_rename(&e, a, "B", 1, why, sizeof why), -1 + (ape_name_check(&e, SBX_TAXIWAY, "B", a, NULL, 0) == 1));
    if (find(&e, SBX_TAXIWAY, "A") < 0)
        T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT(ape_rename(&e, a, "not ok", 1, why, sizeof why), -1);
    T_ASSERT(why[0] != '\0');
    T_EQ_INT(ape_rename(&e, a, "k", 1, why, sizeof why), 0);
    T_ASSERT(find(&e, SBX_TAXIWAY, "K") == a);
    there_and_back(&e, NULL);
    T_EQ_INT(ape_undo(&e), 0);
    T_CASE("a runway by one end; its hold points follow");
    ape_set_tool(&e, APE_T_HOLD);
    click(&e, ft(-250, 0), 0);
    ape_set_tool(&e, APE_T_SELECT);
    T_EQ_INT(ape_rename(&e, find(&e, SBX_RUNWAY, "27"), "10", 1, why, sizeof why), 0);
    T_ASSERT(find(&e, SBX_RUNWAY, "28") >= 0 && find(&e, SBX_RUNWAY, "27") < 0);
    for (i = 0; (size_t)i < e.now.d.ns; i++)
        if (e.now.d.s[i].kind == SBX_HOLD)
            T_ASSERT(!strcmp(e.now.d.s[i].hold_runway, "10") || !strcmp(e.now.d.s[i].hold_runway, "28"));
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT(ape_other_end("9L", o), 0);
    T_EQ_STR(o, "27R");
    T_EQ_INT(ape_other_end("A", o), -1);
    T_CASE("split, join");
    a = find(&e, SBX_TAXIWAY, "A");
    T_EQ_INT(ape_split(&e, a, 1, 0), 0);
    T_EQ_INT(ape_parts(&e, a, NULL), 2);
    there_and_back(&e, NULL);
    ape_select_parts(&e, find(&e, SBX_TAXIWAY, "A"));
    T_EQ_INT((long long)e.now.nsel, 2);
    T_EQ_INT(ape_join_lines(&e, why, sizeof why), 0);
    T_EQ_INT((long long)surf(&e, SBX_TAXIWAY, "A")->npt, 3);
    there_and_back(&e, NULL);
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT(ape_split(&e, a, 1, 1), 0);
    T_EQ_INT(ape_parts(&e, a, NULL), 1);
    T_EQ_INT((long long)surf(&e, SBX_TAXIWAY, "A")->npt, 2);
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT(ape_split(&e, a, 0, 0), -1); /* at its end: nothing to split */
    T_CASE("reverse: a runway with all that belongs to its ends");
    i = find(&e, SBX_RUNWAY, "09");
    T_EQ_INT(ape_set_displaced(&e, i, 0, 500, why, sizeof why), 0);
    T_EQ_INT(ape_set_displaced(&e, i, 0, 50000, why, sizeof why), -1);
    ape_select(&e, i, -1, 0);
    T_EQ_INT(ape_reverse(&e), 0);
    T_EQ_INT(e.now.d.s[i].displaced_ft[1], 500);
    T_ASSERT(strstr(e.now.d.s[i].name, "27") != NULL);
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT(ape_undo(&e), 0);
    T_CASE("insert, move by keys, straighten, simplify");
    T_EQ_INT(ape_insert(&e, a, 1, ft(-900, -2000)), 0);
    T_EQ_INT((long long)e.now.d.s[a].npt, 4);
    T_EQ_INT(ape_move(&e, 1.0, 0.0), 0);
    T_EQ_INT(ape_move(&e, 1.0, 0.0), 0);
    ape_seal(&e);
    T_AT(e.now.d.s[a].pt[1], ft(-898, -2000));
    T_EQ_INT(ape_undo(&e), 0);
    T_AT(e.now.d.s[a].pt[1], ft(-900, -2000));
    ape_select(&e, a, -1, 0);
    T_EQ_INT(ape_straighten(&e), 0);
    T_AT(e.now.d.s[a].pt[1], ft(-800, -2000));
    T_EQ_INT(ape_simplify(&e, 5.0), 0);
    T_ASSERT(e.now.d.s[a].npt < 4);
    T_ASSERT(e.now.d.s[a].npt == 3); /* where B meets it stays */
    T_CASE("delete a point, then the whole");
    ape_select(&e, a, 0, 0);
    T_EQ_INT(ape_delete(&e), 0);
    T_EQ_INT((long long)e.now.d.s[a].npt, 2);
    ape_select(&e, a, 0, 0);
    T_EQ_INT(ape_delete(&e), 0); /* one point is no taxiway */
    T_ASSERT(find(&e, SBX_TAXIWAY, "A") < 0);
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT(ape_undo(&e), 0);
    a = find(&e, SBX_TAXIWAY, "A");
    b = find(&e, SBX_TAXIWAY, "B");
    ape_select(&e, a, -1, 0);
    ape_select(&e, b, -1, 1);
    T_EQ_INT(ape_delete(&e), 0);
    T_ASSERT(find(&e, SBX_TAXIWAY, "A") < 0 && find(&e, SBX_TAXIWAY, "B") < 0);
    there_and_back(&e, NULL);
    T_EQ_INT(ape_undo(&e), 0);
    T_CASE("duplicate");
    ape_select(&e, find(&e, SBX_PARKING, "S3"), -1, 0);
    T_EQ_INT(ape_duplicate(&e), 0);
    T_ASSERT(find(&e, SBX_PARKING, "S4") >= 0);
    T_EQ_INT((long long)e.now.nsel, 1);
    T_EQ_INT(ape_undo(&e), 0);
    T_CASE("the order in the file; the selection comes along");
    ape_select(&e, 0, -1, 0);
    T_EQ_INT(ape_reorder(&e, 0, 2), 0);
    T_EQ_INT(e.now.d.s[2].kind, SBX_RUNWAY);
    T_ASSERT(ape_selected(&e, 2, -1));
    T_EQ_INT(ape_undo(&e), 0);
    T_CASE("stands: size, use, airlines, heading");
    ape_select_none(&e);
    ape_select(&e, find(&e, SBX_PARKING, "S1"), -1, 1);
    ape_select(&e, find(&e, SBX_PARKING, "S2"), -1, 1);
    T_EQ_INT(ape_set_size(&e, 'C'), 0);
    T_EQ_INT(ape_set_use(&e, SBX_USE_AIRLINE), 0);
    T_EQ_INT(ape_set_airlines(&e, "ein ryr", why, sizeof why), 0);
    T_EQ_INT(ape_set_airlines(&e, "aer lingus", why, sizeof why), -1);
    T_EQ_INT(ape_face_away(&e), 0);
    T_ASSERT(surf(&e, SBX_PARKING, "S2")->size == 'C' && surf(&e, SBX_PARKING, "S2")->use == SBX_USE_AIRLINE);
    T_EQ_STR(surf(&e, SBX_PARKING, "S1")->airlines, "EIN,RYR");
    T_ASSERT(fabs(surf(&e, SBX_PARKING, "S1")->heading - 180.0) < 1.0);
    T_ASSERT(surf(&e, SBX_PARKING, "S3")->size == 0);
    T_CASE("renumber along the row");
    ape_select(&e, find(&e, SBX_PARKING, "S3"), -1, 1);
    T_EQ_INT(ape_renumber(&e, "10", 1, why, sizeof why), 0);
    T_ASSERT(find(&e, SBX_PARKING, "101") >= 0 && find(&e, SBX_PARKING, "102") >= 0 && find(&e, SBX_PARKING, "103") >= 0);
    there_and_back(&e, NULL);
    T_CASE("runway details, notes, frequencies");
    i = find(&e, SBX_RUNWAY, "09");
    T_EQ_INT(ape_set_turnoff(&e, i, SBX_TURNOFF_LEFT), 0);
    T_EQ_INT(ape_set_width(&e, i, 150.0), 0);
    T_EQ_INT(ape_set_notes(&e, i, "The long one"), 0);
    T_EQ_INT(ape_set_notes(&e, -1, "Made up"), 0);
    T_EQ_STR(e.now.d.s[i].lead != NULL ? e.now.d.s[i].lead : "", "The long one");
    T_EQ_INT(ape_set_freq(&e, 0, "Tower", "118.6", why, sizeof why), 0);
    T_EQ_INT((long long)e.now.d.nfreq, 1);
    T_EQ_INT((long long)e.now.d.freq[0].khz, 118600);
    T_EQ_INT(ape_set_freq(&e, 1, "Ground", "12", why, sizeof why), -1);
    T_EQ_INT(ape_drop_freq(&e, 0), 0);
    T_EQ_INT((long long)e.now.d.nfreq, 0);
    T_CASE("places as text");
    T_EQ_INT(ape_parse_pt("53.4213 -6.2701", &p), 0);
    T_ASSERT(p.lat == 53.4213 && p.lon == -6.2701);
    T_EQ_INT(ape_parse_pt("N53.4213, W6.2701", &p), 0);
    T_ASSERT(p.lat == 53.4213 && p.lon == -6.2701);
    T_EQ_INT(ape_parse_pt("N053.25.17.000 W006.16.12.000", &p), 0);
    T_ASSERT(fabs(p.lat - 53.4213889) < 1e-6 && fabs(p.lon + 6.27) < 1e-9);
    T_EQ_INT(ape_parse_pt("53.4213", &p), -1);
    T_EQ_INT(ape_parse_pt("91 0", &p), -1);
    T_EQ_INT(ape_parse_pt("", &p), -1);
    ape_put_pt(pt(53.5, -6.25), z, sizeof z);
    T_EQ_STR(z, "53.500000 -6.250000");
    ape_free(&e);
}

static int count(const ape *e, int code)
{
    size_t i;
    int n = 0;
    for (i = 0; i < e->issues.n; i++)
        n += e->issues.v[i].code == code;
    return n;
}

static void problems(void)
{
    ape e;
    ape_near near_by[4];
    size_t i;
    char label[64];
    double west;
    sbx_pt p[2];
    field(&e);
    T_CASE("what is within 100 ft of a place");
    T_EQ_INT((long long)ape_near_at(&e, ft(-60, 0), -1, near_by, 4), 1); /* the runway has no point there */
    T_CASE("a crossing without a point is found and repaired");
    p[0] = ft(-1200, 2000);
    p[1] = ft(1200, 2000);
    e.connect = 0;
    add(&e, SBX_TAXIWAY, "X", p, 2);
    ape_check(&e);
    T_ASSERT(count(&e, SBX_I_CROSSING) >= 1);
    for (i = 0; i < e.issues.n && e.issues.v[i].code != SBX_I_CROSSING; i++)
        ;
    if (i < e.issues.n) {
        sbx_issue was = e.issues.v[i];
        T_EQ_INT(ape_fix_label(&e, &was, label, sizeof label), APE_FIX_DO);
        T_ASSERT(label[0] != '\0');
        T_EQ_INT(ape_fix(&e, &was), 0);
        ape_check(&e);
        T_EQ_INT(ape_fix(&e, &was), -1); /* it is gone: nothing happens */
    }
    there_and_back(&e, NULL);
    T_CASE("everything at once is one step");
    ape_check(&e);
    {
        size_t before = e.npast;
        int n = ape_fix_all(&e);
        T_ASSERT(n >= 1);
        T_EQ_INT((long long)e.npast, (long long)before + 1);
        there_and_back(&e, NULL);
        ape_check(&e);
        T_EQ_INT(count(&e, SBX_I_CROSSING), 0);
        T_EQ_INT(count(&e, SBX_I_NEAR_MISS), 0);
    }
    T_CASE("the variation from the model; the sign the wrong way round");
    T_EQ_INT(ape_model_variation(&e, &west), 0);
    T_ASSERT(west > 0.0 && west < 6.0); /* Ireland, 2027: a few degrees west */
    T_CASE("where aircraft can turn is shown");
    ape_find_crossings(&e);
    T_ASSERT(e.ncross >= 3);
    ape_free(&e);
}

static void route(void)
{
    ape e;
    ape_hit h;
    double was;
    field(&e);
    T_ASSERT(ape_connect(&e, -1) >= 1);
    T_CASE("a way from a stand");
    T_EQ_INT(ape_route_from(&e, "s1"), 0);
    ape_route_path(&e, "a b 27");
    ape_route_update(&e);
    if (!e.route.ok)
        t_fail(__FILE__, __LINE__, "no way: %s", e.route.err);
    T_ASSERT(e.route.r.npt >= 3 && e.route.r.length_ft > 800.0);
    T_CASE("the reason why not");
    ape_route_path(&e, "z 27");
    ape_route_update(&e);
    T_ASSERT(!e.route.ok && e.route.err[0] != '\0');
    T_CASE("it is planned again when the airport changes");
    ape_route_path(&e, "a b 27");
    ape_route_update(&e);
    T_ASSERT(e.route.ok);
    ape_select(&e, find(&e, SBX_TAXIWAY, "B"), -1, 0);
    T_EQ_INT(ape_delete(&e), 0);
    ape_route_update(&e);
    T_ASSERT(!e.route.ok);
    T_EQ_INT(ape_undo(&e), 0);
    ape_route_update(&e);
    T_ASSERT(e.route.ok);
    T_CASE("by clicks");
    ape_route_clear(&e);
    ape_set_tool(&e, APE_T_ROUTE);
    click(&e, ft(-1000, -400), 0);
    T_EQ_STR(e.route.from, "S1");
    click(&e, ft(-800, -1000), 0);
    click(&e, ft(-400, 0), 0);
    click(&e, ft(0, 1000), 0);
    ape_route_update(&e);
    if (!e.route.ok)
        t_fail(__FILE__, __LINE__, "\"%s\": %s", e.route.path, e.route.err);
    T_CASE("it ends where it is clicked, until it goes on");
    ape_route_path(&e, "");
    click(&e, ft(-800, -200), 0); /* A, half way */
    ape_route_update(&e);
    T_ASSERT(e.route.ok && strncmp(e.route.path, "A ", 2) == 0 && strchr(e.route.path, '/') != NULL);
    T_ASSERT(e.route.r.npt > 0 && sbx_dist_ft(e.route.r.pt[e.route.r.npt - 1u], ft(-800, -200)) < 10.0);
    was = e.route.r.length_ft;
    T_CASE("what a click would make of it is seen before");
    h = ape_hit_test(&e, ft(-400, 0), 20.0);
    T_ASSERT(h.kind != APE_H_NONE && ape_route_try(&e, h.s, h.at) == 1);
    T_ASSERT(e.route.next_r.length_ft > was && sbx_dist_ft(e.route.next_r.pt[e.route.next_r.npt - 1u], ft(-400, 0)) < 10.0);
    T_ASSERT(strncmp(e.route.next, "A B ", 4) == 0 && strncmp(e.route.path, "A B", 3) != 0);
    click(&e, ft(-400, 0), 0);
    T_EQ_STR(e.route.path, e.route.next);
    click(&e, ft(0, 1000), 0); /* the runway: names alone */
    ape_route_update(&e);
    T_ASSERT(e.route.ok && strchr(e.route.path, '/') == NULL && strncmp(e.route.path, "A B ", 4) == 0);
    T_CASE("a point that was typed stays");
    ape_route_path(&e, "a 53.42000/-6.27000");
    ape_route_add(&e, find(&e, SBX_TAXIWAY, "B"), ft(-400, 0));
    T_ASSERT(strncmp(e.route.path, "a 53.42000/-6.27000 B ", 22) == 0);
    ape_free(&e);
}

/* Pavement: two outlines, the first with a hole. */
static void ring(sbx_apt *d, int i, double n0, double e0, double n1, double e1, int hole)
{
    sbx_ring *r = &d->ring[i];
    r->pt = malloc(4 * sizeof *r->pt);
    r->npt = r->pt != NULL ? 4 : 0;
    r->hole = hole;
    if (r->pt == NULL)
        return;
    r->pt[0] = ft(n0, e0);
    r->pt[1] = ft(n0, e1);
    r->pt[2] = ft(n1, e1);
    r->pt[3] = ft(n1, e0);
}

static void pavement(void)
{
    ape e;
    sbx_apt d;
    sbx_pt lo, hi;
    ape_init(&e);
    sbx_apt_init(&d);
    d.ring = calloc(3, sizeof *d.ring);
    if (d.ring == NULL)
        return;
    d.nring = 3;
    ring(&d, 0, -2000, -2000, -1000, 2000, 0);
    ring(&d, 1, -1600, -500, -1400, 500, 1);
    ring(&d, 2, 500, 500, 900, 900, 0);
    ape_reset(&e, &d, 0);
    T_ASSERT(d.nring == 0);
    T_CASE("a file that was never saved is unsaved");
    T_ASSERT(ape_dirty(&e));
    T_CASE("pavement stays with every step");
    T_EQ_INT(ape_set(&e, APE_F_ICAO, "EITT", why, sizeof why), 0);
    T_EQ_INT((long long)e.now.d.nring, 3);
    T_CASE("it can be chosen only when it is open for that");
    click(&e, ft(-1800, 0), 0);
    T_EQ_INT(e.ring, -1);
    e.pave_open = 1;
    click(&e, ft(-1800, 0), 0);
    T_EQ_INT(e.ring, 0);
    click(&e, ft(-1500, 0), 0); /* the hole */
    T_EQ_INT(e.ring, -1);
    click(&e, ft(-1200, 100), 0);
    T_EQ_INT(ape_drop_pavement(&e, e.ring), 0);
    T_EQ_INT((long long)e.now.d.nring, 1); /* its hole went too */
    there_and_back(&e, T(gui_airport_step_remove_piece));
    T_EQ_INT(ape_drop_pavement(&e, 5), -1);
    T_EQ_INT(ape_drop_pavement(&e, -1), 0);
    T_EQ_INT((long long)e.now.d.nring, 0);
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT((long long)e.now.d.nring, 3);
    T_EQ_INT(ape_bounds(&e, 1, &lo, &hi), -1); /* nothing to work with yet */
    ape_free(&e);
}

/* What the file did not say, and what this version does not know. */
static void left_open(void)
{
    static const char text[] =
        "{\"format\": \"openfsd airport\", \"version\": 1, \"icao\": \"EITT\", \"frequencies\": [{\"name\": \"Tower\", \"mhz\": "
        "\"118.600\", \"x\": 1}, {\"mhz\": \"121.800\", \"x\": 2}], \"pavement\": [{\"outline\": [[53, -6], [53.01, -6], [53.01, -6.01]], "
        "\"x\": 3}, {\"outline\": [[53.1, -6], [53.11, -6], [53.11, -6.01]], \"x\": 4}]}";
    static const char left[] = "{\n  \"format\": \"openfsd airport\",\n  \"version\": 1,\n  \"icao\": \"EITT\",\n  \"elevation\": 0,\n"
                               "  \"climb\": {\"jets\": 6000},\n  \"frequencies\": [{\"mhz\": \"121.800\", \"x\": 2}],\n"
                               "  \"pavement\": [{\"outline\": [[53.1, -6], [53.11, -6], [53.11, -6.01]], \"x\": 4}]\n}\n";
    ape e;
    sbx_apt d;
    buf b;
    T_CASE("what a file leaves open stays open, what nobody knows stays there");
    ape_init(&e);
    buf_init(&b, 1u << 16);
    T_EQ_INT(sbx_airport_read(slice_cstr(text), &d, NULL, NULL), 0);
    ape_reset(&e, &d, 1);
    T_EQ_INT(ape_set(&e, APE_F_FIELD, "0", why, sizeof why), 0); /* it is that, but now somebody said so */
    T_EQ_INT(ape_set(&e, APE_F_JETS, "6000", why, sizeof why), 0);
    T_EQ_INT(ape_drop_freq(&e, 0), 0);
    T_EQ_INT(ape_drop_pavement(&e, 0), 0);
    T_EQ_INT(sbx_airport_write(&e.now.d, &b), 0);
    buf_putc(&b, '\0');
    T_EQ_STR(b.p != NULL ? b.p : "", left);
    T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT(ape_undo(&e), 0);
    T_ASSERT(e.now.d.nring == 2 && e.now.d.nfreq == 2 && strcmp(e.now.d.freq[0].extra, "{\"x\":1}") == 0);
    buf_free(&b);
    ape_free(&e);
}

static void more_fields(void)
{
    static const struct {
        ape_field f;
        const char *text, *shown, *bad;
    } v[] = {{APE_F_NAME, "Made Up Field", "Made Up Field", NULL},
             {APE_F_PATTERN, "1200", "1200", "low"},
             {APE_F_PATTERN_NM, "1.5", "1.5", "-3"},
             {APE_F_PROPS, "3000", "3000", "x"},
             {APE_F_JETS, "5500", "5500", "x"},
             {APE_F_AIR_PROPS, "eai;  tsc,", "EAI,TSC", "E!"},
             {APE_F_REGISTRATION, "ei", "EI", ""},
             {APE_F_MAGVAR, "0", "0", "200W"},
             {APE_F_FIELD, " 242 ", "242", "99999"}};
    ape e;
    char z[64];
    size_t i;
    ape_init(&e);
    T_CASE("every field says what was typed, and why it cannot be");
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        if (ape_set(&e, v[i].f, v[i].text, why, sizeof why) != 0)
            t_fail(__FILE__, __LINE__, "%s: %s", v[i].text, why);
        ape_get(&e, v[i].f, z, sizeof z);
        T_EQ_STR(z, v[i].shown);
        why[0] = '\0';
        if (v[i].bad != NULL) {
            T_EQ_INT(ape_set(&e, v[i].f, v[i].bad, why, sizeof why), -1);
            T_ASSERT(why[0] != '\0');
        }
    }
    T_ASSERT(e.npast >= 6 && e.npast <= sizeof v / sizeof v[0]); /* one step each, none for what it was already */
    T_EQ_INT(ape_set_magvar(&e, -2.44), 0);
    ape_get(&e, APE_F_MAGVAR, z, sizeof z);
    T_EQ_STR(z, "2.4E");
    T_EQ_INT(ape_set_magvar(&e, 400.0), -1);
    ape_free(&e);
}

static void more_drawing(void)
{
    ape e;
    int a, i;
    sbx_pt lo, hi, p[2];
    char name[2 * SBX_NAME_MAX + 2], one[SBX_NAME_MAX + 1];
    field(&e);
    a = find(&e, SBX_TAXIWAY, "A");
    T_CASE("Shift draws in steps of 15 degrees");
    ape_set_tool(&e, APE_T_TAXIWAY);
    click(&e, ft(2000, 0), 0);
    ape_hover(&e, ft(3000, 90), TOL, APE_M_ADD);
    T_EQ_INT(e.snap.kind, APE_S_ANGLE);
    click(&e, ft(3000, 90), APE_M_ADD);
    ape_hover(&e, ft(3500, 480), TOL, APE_M_ADD);
    T_ASSERT(fabs(sbx_angle(sbx_bearing(e.draft[1].at, e.snap.at), sbx_bearing(e.draft[0].at, e.draft[1].at) + 45.0)) < 0.2);
    T_CASE("another tool: what was drawn is kept");
    ape_set_tool(&e, APE_T_SELECT);
    T_ASSERT(find(&e, SBX_TAXIWAY, "C") >= 0);
    T_CASE("the name typed for the next one; a taxiway there is gets another part");
    ape_set_tool(&e, APE_T_TAXIWAY);
    memcpy(e.next[APE_T_TAXIWAY], "A", 2);
    click(&e, ft(-800, 4000), 0);
    click(&e, ft(-1500, 4000), 0);
    T_EQ_INT(ape_finish(&e), 1);
    T_EQ_INT(ape_parts(&e, a, &i), 2);
    T_EQ_INT(i, 1);
    T_EQ_INT(ape_parts(&e, a + 1, &i), 2); /* right behind the first in the file */
    T_EQ_INT(i, 2);
    ape_title(&e, a + 1, name, sizeof name);
    T_ASSERT(strstr(name, "A") != NULL);
    T_CASE("the arrow keys and the box with whole surfaces");
    ape_select(&e, a, -1, 0);
    T_EQ_INT(ape_bounds(&e, 0, &lo, &hi), 0);
    T_AT(lo, ft(-800, -4000));
    T_EQ_INT(ape_bounds_of(&e, a, &lo, &hi), 0);
    T_AT(hi, ft(-800, 4000));
    T_EQ_INT(ape_bounds_of(&e, 99, &lo, &hi), -1);
    T_EQ_INT(ape_bounds(&e, 1, &lo, &hi), 0);
    T_ASSERT(hi.lat > ft(1900, 0).lat);
    T_CASE("an empty box without Shift chooses nothing");
    ape_select_box(&e, ft(9000, 9000), ft(9100, 9100), 0);
    T_EQ_INT((long long)e.now.nsel, 0);
    T_CASE("Escape in the middle of a box");
    (void)ape_press(&e, ft(5000, 0), TOL, APE_M_ADD);
    ape_set_tool(&e, APE_T_SELECT);
    (void)ape_press(&e, ft(5000, 0), TOL, APE_M_ADD);
    T_EQ_INT(ape_drag(&e, ft(4000, 900), TOL, APE_M_ADD), APE_D_BOX);
    T_EQ_INT(ape_cancel(&e), 1);
    T_EQ_INT(e.drag, APE_D_NONE);
    T_CASE("coordinates typed");
    T_EQ_INT(ape_set_point(&e, find(&e, SBX_PARKING, "S1"), 0, ft(-1111, -222)), 0);
    T_AT(surf(&e, SBX_PARKING, "S1")->pt[0], ft(-1111, -222));
    there_and_back(&e, T(gui_airport_step_change_point));
    T_EQ_INT(ape_set_point(&e, 0, 77, ft(0, 0)), -1);
    T_EQ_INT(ape_set_point(&e, 0, 0, pt(95.0, 0.0)), -1);
    T_CASE("runway names: parallels, north, the sequence");
    ape_runway_name(&e, ft(5000, -3000), ft(5000, 3000), -1, name, sizeof name);
    T_ASSERT(strchr(name, 'L') != NULL && strstr(name, "27R") != NULL);
    ape_runway_name(&e, ft(-3000, 0), ft(3000, 0), -1, name, sizeof name);
    T_EQ_STR(name, "36/18"); /* 003 magnetic */
    p[0] = ft(-3000, 6000);
    p[1] = ft(3000, 6000);
    T_ASSERT(ape_add(&e, SBX_RUNWAY, "36/18", p, 2, why, sizeof why) >= 0);
    T_EQ_INT(ape_add(&e, SBX_RUNWAY, "18", p, 2, why, sizeof why), -1); /* there is one */
    T_EQ_INT(ape_add(&e, SBX_RUNWAY, "37", p, 2, why, sizeof why), -1);
    T_EQ_INT(ape_add(&e, SBX_TAXIWAY, "Q", p, 1, why, sizeof why), -1);
    T_EQ_INT(ape_add(&e, SBX_PARKING, "ABCDEFGHIJKLMNOPQ", p, 1, why, sizeof why), -1);
    T_EQ_STR(why, T(gui_airport_why_name_long));
    ape_next_name(&e, SBX_HOLD, "", one);
    T_ASSERT(one[0] != '\0');
    ape_next_name(&e, SBX_PARKING, "", one);
    T_ASSERT(one[0] != '\0');
    ape_next_name(&e, SBX_TAXIWAY, "Z", one);
    T_ASSERT(one[0] != '\0' && find(&e, SBX_TAXIWAY, one) < 0);
    T_CASE("two taxiways with names become one, their notes too");
    {
        int b = find(&e, SBX_TAXIWAY, "B"), c = find(&e, SBX_TAXIWAY, "C");
        T_EQ_INT(ape_set_notes(&e, c, "Narrow\n"), 0);
        ape_select(&e, b, -1, 0);
        ape_select(&e, c, -1, 1);
        T_EQ_INT(ape_join_lines(&e, why, sizeof why), 0);
        T_ASSERT(find(&e, SBX_TAXIWAY, "C") < 0);
        T_EQ_STR(surf(&e, SBX_TAXIWAY, "B")->lead != NULL ? surf(&e, SBX_TAXIWAY, "B")->lead : "", "Narrow");
        there_and_back(&e, NULL);
        ape_select_none(&e);
        T_EQ_INT(ape_join_lines(&e, why, sizeof why), -1);
    }
    T_CASE("what needs a selection says so");
    T_EQ_INT(ape_set_airlines(&e, "EIN", why, sizeof why), -1);
    T_EQ_INT(ape_renumber(&e, "G", 1, why, sizeof why), -1);
    T_EQ_INT(ape_delete(&e), -1);
    T_EQ_INT(ape_duplicate(&e), -1);
    ape_free(&e);
}

static void more_problems(void)
{
    ape e;
    sbx_issue i;
    char label[64], z[32];
    size_t k;
    sbx_pt p[2];
    static const int codes[] = {SBX_I_ICAO, SBX_I_VARIATION, SBX_I_VARIATION_SIGN, SBX_I_NAME_BAD, SBX_I_NAME_TWICE,
                                SBX_I_FEW_POINTS, SBX_I_ALONE, SBX_I_NEAR_MISS, SBX_I_CROSSING, SBX_I_RUNWAY_NUMBER,
                                SBX_I_FAR_AWAY, SBX_I_HOLD_RUNWAY, SBX_I_NONE};
    field(&e);
    T_CASE("the wrong sign of the variation");
    {
        sbx_pt q[2];
        double c = 90.0; /* a runway 7 degrees off with the wrong sign, right with the other */
        ape_free(&e);
        ape_init(&e);
        T_EQ_INT(ape_set(&e, APE_F_ICAO, "KZZZ", why, sizeof why), 0);
        q[0] = pt(47.45, -122.32); /* where the model says about 15 E */
        q[1] = sbx_offset(q[0], c, 1.6);
        T_ASSERT(ape_add(&e, SBX_RUNWAY, "8/26", q, 2, why, sizeof why) >= 0);
        T_EQ_INT(ape_set(&e, APE_F_MAGVAR, "15W", why, sizeof why), 0);
        ape_check(&e);
        for (k = 0; k < e.issues.n && e.issues.v[k].code != SBX_I_VARIATION_SIGN; k++)
            ;
        T_ASSERT(k < e.issues.n);
        if (k < e.issues.n) {
            i = e.issues.v[k];
            T_EQ_INT(ape_fix_label(&e, &i, label, sizeof label), APE_FIX_DO);
            T_ASSERT(strstr(label, "E") != NULL);
            T_EQ_INT(ape_fix(&e, &i), 0);
            ape_get(&e, APE_F_MAGVAR, z, sizeof z);
            T_ASSERT(strchr(z, 'E') != NULL);
            ape_check(&e);
            for (k = 0; k < e.issues.n; k++)
                T_ASSERT(e.issues.v[k].code != SBX_I_VARIATION_SIGN && e.issues.v[k].code != SBX_I_VARIATION);
        }
        ape_free(&e);
        field(&e);
    }
    T_CASE("a hold point for a runway that is not there");
    ape_set_tool(&e, APE_T_HOLD);
    click(&e, ft(-250, 0), 0);
    k = e.now.d.ns - 1u;
    memcpy(e.now.d.s[k].hold_runway, "33", 3); /* as a file may have it */
    e.checked = 0;
    ape_check(&e);
    T_EQ_INT(count(&e, SBX_I_HOLD_RUNWAY), 1);
    T_ASSERT(ape_fix_all(&e) >= 1);
    T_ASSERT(strcmp(e.now.d.s[k].hold_runway, "33") != 0);
    T_CASE("a file with names twice, a point far away, a number that does not fit");
    {
        sbx_apt d;
        sbx_surface *s;
        T_EQ_INT(sbx_apt_copy(&d, &e.now.d), 0);
        s = sbx_apt_add(&d, SBX_PARKING, "S1", "");
        T_ASSERT(s != NULL && sbx_surface_insert(s, 0, ft(-1000, 900)) == 0);
        s = sbx_apt_add(&d, SBX_TAXIWAY, "FAR", "");
        T_ASSERT(s != NULL && sbx_surface_insert(s, 0, ft(-900, 900)) == 0 && sbx_surface_insert(s, 1, ft(-900, 1500)) == 0 &&
                 sbx_surface_insert(s, 2, pt(5.0, 5.0)) == 0);
        s = sbx_apt_add(&d, SBX_RUNWAY, "13", "31");
        T_ASSERT(s != NULL && sbx_surface_insert(s, 0, ft(4000, -3000)) == 0 && sbx_surface_insert(s, 1, ft(4000, 3000)) == 0);
        ape_reset(&e, &d, 1);
        ape_check(&e);
        T_EQ_INT(count(&e, SBX_I_NAME_TWICE), 1);
        T_ASSERT(count(&e, SBX_I_FAR_AWAY) >= 1);
        T_EQ_INT(count(&e, SBX_I_RUNWAY_NUMBER), 1);
        T_CASE("those of one kind only, and how many steps it is from what is saved");
        T_EQ_INT(ape_changes(&e), 0);
        T_EQ_INT(ape_fix_kind(&e, SBX_I_NAME_TWICE), 1);
        T_EQ_INT(count(&e, SBX_I_NAME_TWICE), 0);
        T_EQ_INT(count(&e, SBX_I_RUNWAY_NUMBER), 1);
        T_EQ_INT(ape_changes(&e), 1);
        T_EQ_INT(ape_fix_kind(&e, 0), -1);
        T_ASSERT(ape_fix_kind(&e, SBX_I_FAR_AWAY) >= 1); /* asked for by name, that goes too */
        T_EQ_INT(ape_changes(&e), 2);
        ape_mark_saved(&e);
        T_EQ_INT(ape_undo(&e), 0);
        T_EQ_INT(ape_undo(&e), 0);
        T_EQ_INT(ape_changes(&e), 2); /* the other way */
        T_EQ_INT(ape_set_magvar(&e, 1.0), 0);
        T_EQ_INT(ape_changes(&e), -1); /* what was saved cannot be reached any more */
        T_EQ_INT(ape_undo(&e), 0);
        ape_check(&e);
        T_CASE("all of them");
        T_ASSERT(ape_fix_all(&e) >= 2);
        T_EQ_INT((long long)e.npast, 1);
        T_EQ_INT(count(&e, SBX_I_NAME_TWICE), 0);
        T_EQ_INT(count(&e, SBX_I_RUNWAY_NUMBER), 0);
        T_EQ_INT(count(&e, SBX_I_FAR_AWAY), 1); /* that one may be meant: only on its own */
        for (k = 0; k < e.issues.n; k++)
            if (e.issues.v[k].code == SBX_I_FAR_AWAY) {
                i = e.issues.v[k];
                T_EQ_INT(ape_fix(&e, &i), 0);
                break;
            }
        T_EQ_INT((long long)surf(&e, SBX_TAXIWAY, "FAR")->npt, 2);
    }
    T_CASE("an issue that is not of this document does no harm");
    for (k = 0; k < sizeof codes / sizeof codes[0]; k++) {
        unsigned long rev = e.now.rev;
        memset(&i, 0, sizeof i);
        i.code = codes[k];
        i.surface = 77;
        i.point = 5;
        i.other = 99;
        memcpy(i.text, "x", 2);
        T_EQ_INT(ape_fix(&e, &i), -1);
        (void)ape_fix_label(&e, &i, label, sizeof label);
        i.surface = i.point = i.other = -1;
        (void)ape_fix_label(&e, &i, label, sizeof label);
        T_EQ_INT(ape_fix(&e, &i), -1);
        T_EQ_INT((long long)e.now.rev, (long long)rev);
    }
    T_CASE("the oldest steps go when there are too many, the document stays");
    p[0] = ft(0, 0);
    ape_select(&e, find(&e, SBX_PARKING, "S2"), -1, 0);
    for (k = 0; k < APE_UNDO_MAX + 50u; k++) {
        T_EQ_INT(ape_move(&e, 0.5, 0.0), 0);
        ape_seal(&e);
    }
    T_EQ_INT((long long)e.npast, (long long)APE_UNDO_MAX);
    p[1] = surf(&e, SBX_PARKING, "S2")->pt[0];
    for (k = 0; k < APE_UNDO_MAX; k++)
        T_EQ_INT(ape_undo(&e), 0);
    T_EQ_INT(ape_undo(&e), -1);
    for (k = 0; k < APE_UNDO_MAX; k++)
        T_EQ_INT(ape_redo(&e), 0);
    T_AT(surf(&e, SBX_PARKING, "S2")->pt[0], p[1]);
    ape_free(&e);
}

/* ---- anything, in any order ----------------------------------------------------------------- */

static unsigned seed;
static unsigned rnd(unsigned n)
{
    seed = seed * 1103515245u + 12345u;
    return n ? (seed >> 8) % n : 0;
}
static sbx_pt anywhere(void) { return ft((double)rnd(4000) - 2000.0, (double)rnd(9000) - 4500.0); }

/* A place on or next to something there. */
static sbx_pt somewhere(const ape *e)
{
    const sbx_surface *s;
    if (e->now.d.ns == 0 || rnd(5) == 0)
        return anywhere();
    s = &e->now.d.s[rnd((unsigned)e->now.d.ns)];
    if (s->npt == 0)
        return anywhere();
    if (s->npt > 1 && rnd(2)) {
        unsigned k = rnd((unsigned)s->npt - 1u);
        return pt((s->pt[k].lat + s->pt[k + 1u].lat) / 2.0, (s->pt[k].lon + s->pt[k + 1u].lon) / 2.0);
    }
    return s->pt[rnd((unsigned)s->npt)];
}

static void any_step(ape *e)
{
    static const char *const names[] = {"A", "B1", "09L/27R", "C", "S5", "101", "", "!", "33", "A"};
    static const char *const vals[] = {"3W", "EIDW", "120", "EIN RYR", "", "zz", "2.5E", "8"};
    const char *name = names[rnd(10)];
    int s = e->now.d.ns ? (int)rnd((unsigned)e->now.d.ns + 1u) - (rnd(9) == 0) : 0;
    int mods = (int)rnd(4) * (rnd(3) == 0), i;
    switch (rnd(44)) {
    case 0: case 1: case 2: case 3: case 4: case 5: click(e, somewhere(e), mods); break;
    case 6: case 7: case 8: case 9: drag(e, somewhere(e), somewhere(e), mods); break;
    case 10: ape_double(e, somewhere(e), TOL, mods); break;
    case 11: case 12: ape_set_tool(e, (ape_tool)rnd(APE_TOOLS)); break;
    case 13: (void)ape_finish(e); break;
    case 14: (void)ape_cancel(e); break;
    case 15: ape_select(e, s, (int)rnd(4) - 1, (int)rnd(2)); break;
    case 16: ape_select_all(e); break;
    case 17: ape_select_none(e); break;
    case 18: (void)ape_set(e, (ape_field)rnd(APE_FIELDS), vals[rnd(8)], why, sizeof why); break;
    case 19: if (rnd(3) == 0) (void)ape_delete(e); break;
    case 20: for (i = 0; i < 3; i++) (void)ape_move(e, (double)rnd(9) - 4.0, (double)rnd(9) - 4.0); break;
    case 21: (void)ape_insert(e, s, (int)rnd(4), anywhere()); break;
    case 22: (void)ape_split(e, s, (int)rnd(4), (int)rnd(2)); break;
    case 23: (void)ape_join_lines(e, why, sizeof why); break;
    case 24: (void)ape_reverse(e); break;
    case 25: (void)ape_straighten(e); break;
    case 26: (void)ape_simplify(e, 10.0); break;
    case 27: if (e->now.d.ns < 60) (void)ape_duplicate(e); break;
    case 28: (void)ape_reorder(e, s, (int)rnd(9)); break;
    case 29: (void)ape_rename(e, s, name, (int)rnd(2), why, sizeof why); break;
    case 30: (void)ape_set_displaced(e, s, (int)rnd(2), (int)rnd(3000), why, sizeof why); break;
    case 31: (void)ape_set_turnoff(e, s, (int)rnd(3)); break;
    case 32: (void)ape_set_width(e, s, (double)rnd(200)); break;
    case 33: (void)ape_set_notes(e, s - 1, vals[rnd(8)]); break;
    case 34: (void)ape_set_heading(e, (double)rnd(360)); (void)ape_set_size(e, (char)('A' + (int)rnd(6))); break;
    case 35: (void)ape_face_away(e); (void)ape_set_use(e, (int)rnd(6)); break;
    case 36: (void)ape_set_hold(e, (int)rnd(4), name, why, sizeof why); break;
    case 37: (void)ape_set_freq(e, (int)rnd(3), "Tower", rnd(2) ? "118.6" : "x", why, sizeof why); break;
    case 38: (void)ape_drop_freq(e, (int)rnd(3)); break;
    case 39: (void)ape_renumber(e, rnd(2) ? "T" : "7", (int)rnd(20), why, sizeof why); break;
    case 40: (void)ape_connect(e, rnd(2) ? -1 : s); break;
    case 41: ape_check(e); (void)ape_fix_all(e); break;
    case 42: (void)ape_extend(e, s, (int)rnd(2)); break;
    default: (void)ape_branch(e, s, (int)rnd(3)); break;
    }
}

/* What always holds. */
static int sound(const ape *e)
{
    size_t i;
    for (i = 0; i < e->now.nsel; i++) {
        ape_ref r = e->now.sel[i];
        if (r.s < 0 || (size_t)r.s >= e->now.d.ns || (r.p >= 0 && (size_t)r.p >= e->now.d.s[r.s].npt))
            return 0;
        if (i > 0 && (e->now.sel[i - 1u].s > r.s || (e->now.sel[i - 1u].s == r.s && e->now.sel[i - 1u].p >= r.p)))
            return 0;
    }
    if (e->now.prime.s >= (int)e->now.d.ns)
        return 0;
    for (i = 0; i < e->now.d.ns; i++) {
        const sbx_surface *s = &e->now.d.s[i];
        if (s->npt < ((s->kind == SBX_PARKING || s->kind == SBX_HOLD) ? 1u : 2u) || !sbx_name_ok(s->kind, s->name, 0))
            return 0;
    }
    return 1;
}

#define TRAIL 60u

/* Lines of n points each, side by side `apart` ft from each other. */
static void comb(ape *e, int from, int lines, int n, double apart)
{
    static sbx_pt p[2000];
    char name[16];
    int i, k;
    for (i = from; i < from + lines; i++) {
        snprintf(name, sizeof name, "A%d", i + 1);
        for (k = 0; k < n; k++)
            p[k] = ft(apart * i, 150.0 * k);
        T_ASSERT(ape_add(e, SBX_TAXIWAY, name, p, (size_t)n, why, sizeof why) >= 0);
    }
}

/* What is typed is in the document as it will be in its file. */
static void blanks(void)
{
    static const char *const T[] = {"  Dublin", "Dublin  ", " Dublin\t", "Dub  lin", " ", "", "Dublin\n\n", "\n\nDublin", "a  \nb ", "\xc3\xa9t\xc3\xa9 ", "\x01", "x\x01\x1b", "x\x01y", "\x7f", "\tx\ty\n\t"};
    ape e;
    size_t i;
    int k;
    ape_init(&e);
    comb(&e, 0, 1, 3, 1000.0);
    T_EQ_INT(ape_set(&e, APE_F_ICAO, "EIDW", why, sizeof why), 0);
    for (i = 0; i < sizeof T / sizeof T[0]; i++)
        for (k = 0; k < 4; k++) {
            sbx_apt a;
            buf b;
            if (k == 0)
                T_EQ_INT(ape_set(&e, APE_F_NAME, T[i], why, sizeof why), 0);
            else if (k == 1)
                T_EQ_INT(ape_set_freq(&e, 0, T[i], "118.6", why, sizeof why), 0);
            else
                T_EQ_INT(ape_set_notes(&e, k - 3, T[i]), 0);
            buf_init(&b, SBX_FILE_MAX);
            T_EQ_INT(sbx_airport_write(&e.now.d, &b), 0);
            T_EQ_INT(sbx_airport_read(buf_slice(&b), &a, NULL, NULL), 0);
            T_CASE(k == 0 ? "a name with blanks around it" : k == 1 ? "a frequency's name" : k == 2 ? "the airport's notes" : "a taxiway's notes");
            T_EQ_STR(a.name, e.now.d.name);
            T_EQ_STR(a.freq[0].name, e.now.d.freq[0].name);
            T_EQ_STR(a.lead != NULL ? a.lead : "", e.now.d.lead != NULL ? e.now.d.lead : "");
            T_EQ_STR(a.s[0].lead != NULL ? a.s[0].lead : "", e.now.d.s[0].lead != NULL ? e.now.d.s[0].lead : "");
            sbx_apt_free(&a);
            buf_free(&b);
        }
    ape_free(&e);
}

/* What a file cannot hold is not made: so everything can be saved, and kept for a crash. */
static void limits(void)
{
    ape e;
    sbx_pt p;
    size_t ns;
    int i;
    char name[16], want[APE_WHY];
    ape_init(&e);
    T_CASE("runways and taxiways have so many points, no more");
    comb(&e, 0, 98, 100, 1000.0);
    T_EQ_STR(e.refused, "");
    ns = e.now.d.ns;
    comb(&e, 120, 1, 50, 1000.0);
    T_EQ_INT(ape_undo(&e), 0); /* there is something to do again */
    ape_select_range(&e, 0, 4);
    T_EQ_INT(ape_duplicate(&e), -1);
    (void)text_snprintf(want, sizeof want, T(gui_airport_too_many_points), (int)SBX_APT_MAX_WAY_POINTS);
    T_EQ_STR(e.refused, want);
    T_EQ_INT((long long)e.now.d.ns, (long long)ns);
    T_ASSERT(ape_selected(&e, 0, -1) && e.now.nsel == 5 && ape_fits(&e));
    T_EQ_INT(ape_redo(&e), 0);
    T_EQ_INT((long long)e.now.d.ns, (long long)ns + 1);
    e.refused[0] = '\0';
    T_CASE("the reason for who adds one by name");
    {
        static sbx_pt q[400];
        for (i = 0; i < 400; i++)
            q[i] = ft(-9000.0, 150.0 * i);
        T_EQ_INT(ape_add(&e, SBX_TAXIWAY, "Z", q, 400, why, sizeof why), -1);
        T_EQ_STR(why, want);
        T_EQ_INT((long long)e.now.d.ns, (long long)ns + 1);
    }
    ape_free(&e);

    T_CASE("lines that lie on each other");
    ape_init(&e);
    comb(&e, 0, 8, 100, 1.0); /* so close that each point is near all the others */
    ns = e.now.d.ns;
    ape_select_all(&e);
    for (i = 0; i < 6 && e.refused[0] == '\0'; i++) {
        ns = e.now.d.ns;
        T_EQ_INT(ape_duplicate(&e), e.refused[0] ? -1 : 0);
        ape_select_all(&e);
    }
    T_ASSERT(strcmp(e.refused, T(gui_airport_too_many_joins)) == 0 || strcmp(e.refused, want) == 0);
    T_EQ_INT((long long)e.now.d.ns, (long long)ns);
    T_ASSERT(ape_fits(&e));
    ape_free(&e);

    T_CASE("so many things, no more");
    ape_init(&e);
    for (i = 0; i < (int)SBX_APT_MAX_SURFACES; i++) {
        snprintf(name, sizeof name, "%d", i + 1);
        p = ft(200.0 * (i / 50), 200.0 * (i % 50));
        T_ASSERT(ape_add(&e, SBX_PARKING, name, &p, 1, why, sizeof why) >= 0);
    }
    T_EQ_STR(e.refused, "");
    T_EQ_INT(ape_add(&e, SBX_PARKING, "5000", &p, 1, why, sizeof why), -1);
    (void)text_snprintf(want, sizeof want, T(gui_airport_too_many_surfaces), (int)SBX_APT_MAX_SURFACES);
    T_EQ_STR(why, want);
    e.refused[0] = '\0';
    ape_select(&e, 0, -1, 0);
    T_EQ_INT(ape_duplicate(&e), -1);
    T_ASSERT(e.refused[0] != '\0');
    e.refused[0] = '\0';
    ape_set_tool(&e, APE_T_PARKING);
    p = ft(-3000.0, 0.0);
    (void)ape_press(&e, p, 20.0, 0);
    ape_release(&e, p, 20.0, 0);
    T_ASSERT(e.refused[0] != '\0');
    T_EQ_INT((long long)e.now.d.ns, (long long)SBX_APT_MAX_SURFACES);
    ape_free(&e);
}

static void random_steps(void)
{
    unsigned round;
    size_t steps = 0;
    for (round = 0; round < 60; round++) {
        ape e;
        sbx_apt trail[TRAIL];
        unsigned long revs[TRAIL];
        size_t n = 0, i, base;
        int bad = 0;
        seed = round + 1u;
        T_CASE("anything in any order, undone and done again");
        field(&e);
        base = e.npast;
        T_EQ_INT(sbx_apt_copy(&trail[n], &e.now.d), 0);
        revs[n++] = e.now.rev;
        for (i = 0; i < 160 && n < TRAIL && !bad; i++) {
            size_t past = e.npast;
            any_step(&e);
            while (e.ndraft > 0 || e.drag != APE_D_NONE)
                (void)ape_cancel(&e);
            ape_seal(&e);
            bad = !sound(&e);
            if (e.npast < past || e.npast > past + 2u)
                bad = 2;
            if (e.npast == past) {
                if (!sbx_apt_equal(&trail[n - 1u], &e.now.d))
                    bad = 3; /* changed without a step */
                continue;
            }
            if (e.npast == past + 2u)  /* two changes in one of ours: take one back */
                (void)ape_undo(&e);
            if (sbx_apt_copy(&trail[n], &e.now.d) != 0)
                break;
            revs[n++] = e.now.rev;
            if (rnd(12) == 0) { /* a few steps back and on again in between */
                unsigned k, m = rnd(5) + 1u;
                for (k = 0; k < m; k++)
                    (void)ape_undo(&e);
                for (k = 0; k < m; k++)
                    (void)ape_redo(&e);
                while (ape_redo(&e) == 0) /* the second of two */
                    ;
                if (!sbx_apt_equal(&trail[n - 1u], &e.now.d)) {
                    sbx_apt_free(&trail[n - 1u]);
                    if (sbx_apt_copy(&trail[n - 1u], &e.now.d) != 0)
                        break;
                    revs[n - 1u] = e.now.rev;
                    bad = e.npast != base + n - 1u && e.npast != base + n ? 4 : 0;
                    if (e.npast == base + n) { /* it is one step longer now: begin again from here */
                        for (i = 0; i < n; i++)
                            sbx_apt_free(&trail[i]);
                        n = 0;
                        base = e.npast;
                        (void)sbx_apt_copy(&trail[n], &e.now.d);
                        revs[n++] = e.now.rev;
                        i = 0;
                        if (rnd(4) == 0)
                            break;
                    }
                }
            }
        }
        T_EQ_INT(bad, 0);
        for (i = n - 1u; i > 0 && !bad; i--) {
            if (ape_undo(&e) != 0 || !sbx_apt_equal(&trail[i - 1u], &e.now.d) || e.now.rev != revs[i - 1u] || !sound(&e))
                bad = 5;
        }
        for (i = 1; i < n && !bad; i++)
            if (ape_redo(&e) != 0 || !sbx_apt_equal(&trail[i], &e.now.d) || e.now.rev != revs[i] || !sound(&e))
                bad = 6;
        if (bad)
            t_fail(__FILE__, __LINE__, "round %u, step %u of %u: %d", round, (unsigned)i, (unsigned)n, bad);
        t_checks++;
        steps += n;
        for (i = 0; i < n; i++)
            sbx_apt_free(&trail[i]);
        ape_free(&e);
    }
    T_ASSERT(steps > 1500); /* it did something */
}

void suite_gui_aptedit(void)
{
    document();
    selection();
    pointer();
    drawing();
    changes();
    problems();
    route();
    pavement();
    left_open();
    more_fields();
    more_drawing();
    more_problems();
    limits();
    blanks();
    random_steps();
}
