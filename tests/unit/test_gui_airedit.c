/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The scenario editor's model (src/gui/airedit.c, airgen.c) without a window:
 * cells, rows, the clipboard, places, the pointer on the map, undo and redo,
 * aircraft by the dozen, repairs. Airport and aircraft are made up. */
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <time.h>

#include "gui/airedit.h"
#include "sweatbox/internal.h"
#include "harness.h"
#include "suites.h"
#include "sweatbox/native.h"
#include "text/gui.h"

#define TOL 50.0
#define FT_LAT (1.0 / (60.0 * 6076.115486))

static char why[AED_WHY];
static char cell_[AED_CELL], no_why[AED_WHY];

static sbx_pt ft(double north, double east)
{
    sbx_pt p;
    p.lat = 53.42 + north * FT_LAT;
    p.lon = -6.28 + east * FT_LAT / cos(53.42 * 3.14159265358979323846 / 180.0);
    return p;
}

static void put_surface(sbx_apt *a, sbx_kind k, const char *n, const char *n2, sbx_pt p, sbx_pt q)
{
    sbx_surface *s = sbx_apt_add(a, k, n, n2);
    T_ASSERT(s != NULL);
    if (s == NULL)
        return;
    T_EQ_INT(sbx_surface_insert(s, 0, p), 0);
    if (k == SBX_RUNWAY || k == SBX_TAXIWAY)
        T_EQ_INT(sbx_surface_insert(s, 1, q), 0);
}

/* Runway 09/27, a taxiway, stands 101 to 108 and two for light aircraft. */
static void airport(sbx_apt *a)
{
    int i;
    char n[4] = "101";
    sbx_apt_init(a);
    memcpy(a->icao, "EITT", 5);
    a->magvar = 3.0;
    a->field_ft = 200.0;
    a->pattern_ft = 1200.0;
    memcpy(a->registration, "EI", 3);
    memcpy(a->jets, "EIN,RYR", 8);
    memcpy(a->turboprops, "EAI", 4);
    put_surface(a, SBX_RUNWAY, "9", "27", ft(0, -4000), ft(0, 4000));
    put_surface(a, SBX_TAXIWAY, "A", "", ft(-800, -4000), ft(-800, 4000));
    for (i = 0; i < 8; i++) {
        n[2] = (char)('1' + i);
        put_surface(a, SBX_PARKING, n, "", ft(-1200, -1000 + 250 * i), ft(0, 0));
        a->s[a->ns - 1u].size = 'C';
        a->s[a->ns - 1u].use = SBX_USE_AIRLINE;
    }
    memcpy(a->s[2].airlines, "EIN", 4);
    put_surface(a, SBX_PARKING, "G1", "", ft(-1200, 2000), ft(0, 0));
    a->s[a->ns - 1u].use = SBX_USE_GA;
    put_surface(a, SBX_PARKING, "G2", "", ft(-1200, 2100), ft(0, 0));
    a->s[a->ns - 1u].use = SBX_USE_GA;
}

static void begin(aed *e)
{
    sbx_apt a;
    aed_init(e);
    airport(&a);
    T_EQ_INT(aed_set_airport(e, &a), 0);
    sbx_apt_free(&a);
}

static const char *get(const aed *e, size_t row, aed_col c)
{
    aed_get(e, row, c, cell_, sizeof cell_);
    return cell_;
}

#define SET(e, row, col, text)                                                                                       \
    do {                                                                                                             \
        t_checks++;                                                                                                  \
        if (aed_set((e), (row), (col), (text), why, sizeof why) != 0)                                                \
            t_fail(__FILE__, __LINE__, "\"%s\": %s", (text), why);                                                   \
    } while (0)
#define REFUSED(e, row, col, text)                                                                                   \
    do {                                                                                                             \
        why[0] = '\0';                                                                                               \
        T_EQ_INT(aed_set((e), (row), (col), (text), why, sizeof why), -1);                                           \
        T_ASSERT(why[0] != '\0');                                                                                    \
    } while (0)

static int same_docs(const aed *e, const sbx_air *b)
{
    sbx_air a;
    int same;
    if (aed_document(e, &a) != 0)
        return 0;
    same = sbx_air_equal(&a, b);
    sbx_air_free(&a);
    return same;
}

/* A text with its values. */
static const char *said(const char *fmt, ...) TEXT_PRINTF(1, 2);
static const char *said(const char *fmt, ...)
{
    static char z[AED_WHY];
    va_list ap;
    va_start(ap, fmt);
    (void)text_vsnprintf(z, sizeof z, fmt, ap);
    va_end(ap);
    return z;
}

static void there_and_back(aed *e, const char *label)
{
    sbx_air a, b;
    unsigned long rev;
    aed_seal(e);
    rev = e->rev;
    aed_update(e);
    T_EQ_INT(aed_document(e, &a), 0);
    if (label != NULL)
        T_EQ_STR(aed_undo_label(e) != NULL ? aed_undo_label(e) : "", label);
    T_EQ_INT(aed_undo(e), 0);
    aed_update(e);
    T_ASSERT(!same_docs(e, &a));
    T_EQ_INT(aed_document(e, &b), 0);
    T_EQ_INT(aed_redo(e), 0);
    aed_update(e);
    T_ASSERT(same_docs(e, &a));
    T_EQ_INT((long long)e->rev, (long long)rev);
    T_EQ_INT(aed_undo(e), 0);
    aed_update(e);
    T_ASSERT(same_docs(e, &b));
    T_EQ_INT(aed_redo(e), 0);
    sbx_air_free(&a);
    sbx_air_free(&b);
}

/* EIN1 on 101, EIN2 on 102, ... */
static void some(aed *e, int n)
{
    int i;
    begin(e);
    for (i = 0; i < n; i++)
        T_EQ_INT(aed_new(e, no_why, sizeof no_why), 0);
    if (n > 0) {
        SET(e, 0, AED_C_CALLSIGN, "EIN1");
        SET(e, 0, AED_C_TYPE, "A320");
        SET(e, 0, AED_C_PLACE, "101");
    }
    aed_mark_all(e);
    if (n > 1) {
        T_EQ_INT(aed_fill_down(e, AED_C_CALLSIGN, why, sizeof why), n - 1);
        T_EQ_INT(aed_fill_down(e, AED_C_TYPE, why, sizeof why), n - 1);
        T_EQ_INT(aed_fill_down(e, AED_C_PLACE, why, sizeof why), n - 1);
    }
    aed_go(e, 0, AED_C_CALLSIGN, 0);
    aed_mark_saved(e);
}

static void cells(void)
{
    aed e;
    begin(&e);
    T_CASE("nothing yet");
    T_ASSERT(aed_blank(&e) && !aed_dirty(&e));
    T_EQ_INT(aed_undo(&e), -1);
    T_ASSERT(aed_current(&e) == NULL);
    T_EQ_STR(get(&e, 0, AED_C_CALLSIGN), "");
    T_EQ_INT(aed_delete(&e), -1);
    T_CASE("a new aircraft is on a free stand, has a callsign and is current");
    T_EQ_INT(aed_new(&e, no_why, sizeof no_why), 0);
    T_ASSERT(!aed_blank(&e) && aed_dirty(&e));
    T_EQ_INT((long long)aed_count(&e), 1);
    T_ASSERT(get(&e, 0, AED_C_CALLSIGN)[0] != '\0');
    T_EQ_STR(get(&e, 0, AED_C_DEP), "EITT");
    there_and_back(&e, T(gui_scenario_undo_add));
    T_CASE("cells: what they take and how they show it");
    SET(&e, 0, AED_C_CALLSIGN, " ein12a ");
    T_EQ_STR(get(&e, 0, AED_C_CALLSIGN), "EIN12A");
    SET(&e, 0, AED_C_TYPE, "b763");
    T_EQ_STR(get(&e, 0, AED_C_TYPE), "B763");
    T_EQ_STR(get(&e, 0, AED_C_ENGINE), T(gui_scenario_cell_jet)); /* it follows from the type */
    SET(&e, 0, AED_C_PLACE, "102");
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "102");
    SET(&e, 0, AED_C_RULES, "i");
    T_EQ_STR(get(&e, 0, AED_C_RULES), "IFR");
    SET(&e, 0, AED_C_ARR, "egll");
    T_EQ_STR(get(&e, 0, AED_C_ARR), "EGLL");
    SET(&e, 0, AED_C_CRUISE, "fl340");
    T_EQ_STR(get(&e, 0, AED_C_CRUISE), "FL340");
    SET(&e, 0, AED_C_CRUISE, "4500");
    T_EQ_STR(get(&e, 0, AED_C_CRUISE), "4500");
    SET(&e, 0, AED_C_CRUISE, "340");
    T_EQ_STR(get(&e, 0, AED_C_CRUISE), "FL340");
    SET(&e, 0, AED_C_CRUISE, "");
    T_EQ_STR(get(&e, 0, AED_C_CRUISE), "");
    SET(&e, 0, AED_C_ROUTE, "nevri ul975 lifff");
    T_EQ_STR(get(&e, 0, AED_C_ROUTE), "NEVRI UL975 LIFFF");
    SET(&e, 0, AED_C_SQUAWK, "0471");
    T_EQ_STR(get(&e, 0, AED_C_SQUAWK), "0471");
    SET(&e, 0, AED_C_AFTER, "2 min");
    T_EQ_STR(get(&e, 0, AED_C_AFTER), "2:00");
    SET(&e, 0, AED_C_AFTER, "90");
    T_EQ_STR(get(&e, 0, AED_C_AFTER), "1:30");
    SET(&e, 0, AED_C_AFTER, "");
    T_EQ_STR(get(&e, 0, AED_C_AFTER), "");
    SET(&e, 0, AED_C_DO, "taxi a 27;say Ready; when you are");
    T_EQ_INT((long long)aed_current(&e)->ncmd, 2);
    T_EQ_STR(get(&e, 0, AED_C_DO), "taxi a 27; say Ready; when you are");
    SET(&e, 0, AED_C_XPDR, "standby");
    T_EQ_STR(get(&e, 0, AED_C_XPDR), T(gui_scenario_cell_standby));
    { /* what a cell shows, and what is suggested for it, can be typed there, in every language */
        const char *const shown[] = {T(gui_scenario_cell_normal), T(gui_scenario_cell_standby), T(gui_scenario_cell_piston), T(gui_scenario_cell_turboprop),
                                     T(gui_scenario_cell_helicopter), T(gui_scenario_cell_jet)};
        const char *const offered[] = {T(gui_scenario_suggest_normal), T(gui_scenario_suggest_standby), T(gui_scenario_suggest_piston), T(gui_scenario_suggest_turboprop),
                                       T(gui_scenario_suggest_helicopter), T(gui_scenario_suggest_jet)};
        size_t i;
        for (i = 0; i < 6; i++) {
            const aed_col c = i < 2 ? AED_C_XPDR : AED_C_ENGINE;
            SET(&e, 0, c, shown[(i + 1u) % 2u + (i & ~(size_t)1u)]); /* another one first */
            SET(&e, 0, c, shown[i]);
            T_EQ_STR(get(&e, 0, c), shown[i]);
            SET(&e, 0, c, shown[(i + 1u) % 2u + (i & ~(size_t)1u)]);
            SET(&e, 0, c, offered[i]);
            T_EQ_STR(get(&e, 0, c), shown[i]);
        }
        SET(&e, 0, AED_C_XPDR, "s");
        T_EQ_STR(get(&e, 0, AED_C_XPDR), T(gui_scenario_cell_standby));
    }
    SET(&e, 0, AED_C_REMARKS, "/v/");
    SET(&e, 0, AED_C_NOTE, "Needs a tug");
    T_CASE("cells: what they refuse, and nothing changes");
    {
        unsigned long rev = e.rev;
        REFUSED(&e, 0, AED_C_CALLSIGN, "E");
        REFUSED(&e, 0, AED_C_CALLSIGN, "EIN 12");
        REFUSED(&e, 0, AED_C_CALLSIGN, "EINEINEIN12");
        REFUSED(&e, 0, AED_C_TYPE, "");
        REFUSED(&e, 0, AED_C_PLACE, "999");
        REFUSED(&e, 0, AED_C_PLACE, "");
        REFUSED(&e, 0, AED_C_RULES, "x");
        REFUSED(&e, 0, AED_C_ARR, "heathrow");
        REFUSED(&e, 0, AED_C_CRUISE, "high");
        REFUSED(&e, 0, AED_C_CRUISE, "FL900");
        REFUSED(&e, 0, AED_C_SQUAWK, "0480");
        REFUSED(&e, 0, AED_C_SQUAWK, "47");
        REFUSED(&e, 0, AED_C_AFTER, "soon");
        REFUSED(&e, 0, AED_C_ROUTE, "A:B");
        REFUSED(&e, 0, AED_C_XPDR, "maybe");
        REFUSED(&e, 0, AED_C_ENGINE, "");
        REFUSED(&e, 7, AED_C_ENGINE, "J");
        T_EQ_INT((long long)e.rev, (long long)rev);
    }
    T_CASE("each cell is a step");
    T_EQ_STR(aed_undo_label(&e), T(gui_scenario_undo_note));
    T_EQ_INT(aed_undo(&e), 0);
    T_EQ_STR(get(&e, 0, AED_C_NOTE), "");
    T_EQ_STR(get(&e, 0, AED_C_REMARKS), "/v/");
    T_EQ_INT(aed_redo(&e), 0);
    T_CASE("the same text again is no step");
    {
        size_t n = e.npast;
        SET(&e, 0, AED_C_NOTE, "Needs a tug");
        T_EQ_INT((long long)e.npast, (long long)n);
    }
    T_CASE("a callsign there is already");
    T_EQ_INT(aed_new(&e, no_why, sizeof no_why), 0);
    REFUSED(&e, 1, AED_C_CALLSIGN, "ein12a");
    T_CASE("empty what can be");
    aed_go(&e, 0, AED_C_ROUTE, 0);
    T_EQ_INT(aed_clear(&e, AED_C_ROUTE), 1);
    T_EQ_STR(get(&e, 0, AED_C_ROUTE), "");
    T_EQ_INT(aed_clear(&e, AED_C_CALLSIGN), -1);
    T_CASE("title, briefing: typing is one step");
    T_EQ_INT(aed_set_head(&e, AED_F_TITLE, "M", why, sizeof why), 0);
    T_EQ_INT(aed_set_head(&e, AED_F_TITLE, "Morning", why, sizeof why), 0);
    T_EQ_INT(aed_set_head(&e, AED_F_BRIEFING, " \x01\n ", why, sizeof why), 0); /* nothing that a file would have */
    T_ASSERT(e.head.briefing == NULL);
    T_EQ_INT(aed_set_head(&e, AED_F_BRIEFING, "Two\nlines", why, sizeof why), 0);
    T_EQ_INT(aed_set_head(&e, AED_F_AIRPORT, "ei dw", why, sizeof why), -1);
    there_and_back(&e, T(gui_scenario_undo_briefing));
    T_EQ_INT(aed_undo(&e), 0);
    T_EQ_STR(e.head.title, "Morning");
    T_EQ_INT(aed_undo(&e), 0);
    T_EQ_STR(e.head.title, "");
    T_EQ_INT(aed_set_embed(&e, 1), 0);
    {
        sbx_air d;
        T_EQ_INT(aed_document(&e, &d), 0);
        T_ASSERT(d.own_airport != NULL && d.own_airport->ns == 12);
        sbx_air_free(&d);
    }
    T_CASE("commands one by one");
    T_EQ_INT(aed_set_command(&e, 0, 2, "in 30 cto", why, sizeof why), 0);
    T_EQ_STR(get(&e, 0, AED_C_DO), "taxi a 27; say Ready; when you are; in 30 cto");
    T_EQ_INT(aed_move_command(&e, 0, 2, 0), 0);
    T_EQ_STR(aed_aircraft(&e, 0)->cmd[1], "in 30 cto");
    T_EQ_INT(aed_set_command(&e, 0, 0, "", why, sizeof why), 0);
    T_EQ_INT((long long)aed_aircraft(&e, 0)->ncmd, 2);
    T_EQ_INT(aed_set_command(&e, 0, 1, "hold", why, sizeof why), 0);
    T_EQ_STR(get(&e, 0, AED_C_DO), "in 30 cto; hold");
    there_and_back(&e, T(gui_scenario_undo_commands));
    aed_free(&e);
}

static void rows(void)
{
    aed e;
    buf b;
    int i;
    char z[SBX_CALLSIGN_MAX + 1];
    some(&e, 5);
    T_CASE("filled down");
    T_EQ_STR(get(&e, 4, AED_C_CALLSIGN), "EIN5");
    T_EQ_STR(get(&e, 4, AED_C_TYPE), "A320");
    T_EQ_STR(get(&e, 4, AED_C_PLACE), "105");
    SET(&e, 0, AED_C_AFTER, "1:00");
    SET(&e, 1, AED_C_AFTER, "1:30");
    aed_go(&e, 0, AED_C_AFTER, 0);
    aed_go(&e, 4, AED_C_AFTER, 1);
    T_EQ_INT((long long)e.nmark, 5);
    T_EQ_INT(aed_fill_down(&e, AED_C_AFTER, why, sizeof why), 4);
    T_EQ_STR(get(&e, 4, AED_C_AFTER), "3:00");
    there_and_back(&e, said(TN(gui_scenario_undo_rows_after, 5), 5));
    SET(&e, 0, AED_C_PLACE, "103"); /* two on one: filling down puts it right */
    aed_mark_all(&e);
    T_EQ_INT(aed_fill_down(&e, AED_C_PLACE, why, sizeof why), 4);
    T_EQ_STR(get(&e, 1, AED_C_PLACE), "104");
    T_EQ_STR(get(&e, 4, AED_C_PLACE), "107");
    T_EQ_INT(aed_undo(&e), 0);
    T_CASE("many at once");
    T_EQ_INT(aed_set_marked(&e, AED_C_RULES, "IFR", why, sizeof why), 5);
    T_EQ_STR(get(&e, 3, AED_C_RULES), "IFR");
    there_and_back(&e, said(TN(gui_scenario_undo_rows_rules, 5), 5));
    T_EQ_INT(aed_set_marked(&e, AED_C_CALLSIGN, "EIN9", why, sizeof why), -1);
    T_EQ_INT(aed_set_marked(&e, AED_C_CRUISE, "tall", why, sizeof why), -1);
    T_CASE("the cursor stops at the edges, Shift chooses a range");
    aed_step_by(&e, -99, -99, 0);
    T_ASSERT(e.cur == 0 && e.col == 0 && e.nmark == 0);
    aed_step_by(&e, 2, 1, 0);
    aed_step_by(&e, 1, 0, 1);
    aed_step_by(&e, 1, 0, 1);
    T_ASSERT(e.cur == 4 && e.col == 1 && e.nmark == 3 && aed_marked(&e, 2));
    aed_step_by(&e, -3, 0, 1);
    T_ASSERT(e.nmark == 2 && aed_marked(&e, 1) && aed_marked(&e, 2));
    T_CASE("delete: the row that follows is current; undo brings back what was chosen");
    T_EQ_INT(aed_delete(&e), 0);
    T_EQ_INT((long long)e.nview, 3);
    T_EQ_STR(get(&e, e.cur, AED_C_CALLSIGN), "EIN4");
    there_and_back(&e, said(TN(gui_scenario_undo_delete_rows, 2), 2));
    T_EQ_INT(aed_undo(&e), 0);
    T_ASSERT(e.nmark == 2 && aed_marked(&e, 1) && aed_marked(&e, 2));
    T_CASE("the last row");
    aed_go(&e, 4, 0, 0);
    T_EQ_INT(aed_delete(&e), 0);
    T_EQ_INT((long long)e.cur, 3);
    T_EQ_INT(aed_undo(&e), 0);
    T_CASE("duplicate: names and stands go on");
    aed_go(&e, 0, 0, 0);
    aed_go(&e, 1, 0, 1);
    T_EQ_INT(aed_duplicate(&e, no_why, sizeof no_why), 0);
    T_EQ_INT((long long)e.nview, 7);
    T_EQ_STR(get(&e, 2, AED_C_CALLSIGN), "EIN6");
    T_EQ_STR(get(&e, 3, AED_C_CALLSIGN), "EIN7");
    T_ASSERT(strcmp(get(&e, 2, AED_C_PLACE), "101") != 0);
    T_ASSERT(e.nmark == 2 && aed_marked(&e, 2) && aed_marked(&e, 3));
    there_and_back(&e, said(TN(gui_scenario_undo_duplicate, 2), 2));
    T_EQ_INT(aed_undo(&e), 0);
    T_CASE("the rules of a new one go with its type until somebody says them");
    {
        char no[AED_WHY];
        size_t r;
        T_EQ_INT(aed_add(&e, AED_C_CALLSIGN, "GABCD", 1, no, sizeof no), 0);
        r = e.cur;
        SET(&e, r, AED_C_TYPE, "C172");
        T_EQ_STR(get(&e, r, AED_C_RULES), "VFR");
        SET(&e, r, AED_C_TYPE, "A320");
        T_EQ_STR(get(&e, r, AED_C_RULES), "IFR");
        SET(&e, r, AED_C_RULES, "VFR");
        SET(&e, r, AED_C_TYPE, "B738");
        T_EQ_STR(get(&e, r, AED_C_RULES), "VFR");
        T_EQ_INT(aed_add(&e, AED_C_TYPE, "AT76", 1, no, sizeof no), 0);
        T_EQ_STR(get(&e, e.cur, AED_C_RULES), "IFR");
        SET(&e, r, AED_C_TYPE, "C172"); /* an older one keeps what it has */
        SET(&e, r, AED_C_RULES, "IFR");
        SET(&e, r, AED_C_TYPE, "PA28");
        T_EQ_STR(get(&e, r, AED_C_RULES), "IFR");
        while (e.nview > 5)
            T_EQ_INT(aed_undo(&e), 0);
    }
    T_CASE("headings, moving, dragging a row");
    aed_go(&e, 1, 0, 0);
    T_EQ_INT(aed_new_heading(&e, "Second wave", no_why, sizeof no_why), 0);
    T_EQ_STR(get(&e, 2, AED_C_TYPE), "Second wave");
    T_ASSERT(aed_aircraft(&e, 2) == NULL && aed_row(&e, 2) != NULL);
    SET(&e, 2, AED_C_CALLSIGN, "Second");
    T_EQ_INT(aed_move(&e, 0), 0);
    T_EQ_STR(get(&e, 1, AED_C_CALLSIGN), "Second");
    T_EQ_INT((long long)e.cur, 1);
    there_and_back(&e, T(gui_scenario_undo_move_row));
    T_EQ_INT(aed_move_to(&e, 1, 5), 0);
    T_EQ_STR(get(&e, 4, AED_C_CALLSIGN), "Second");
    T_EQ_INT(aed_move_to(&e, 4, 0), 0);
    T_EQ_STR(get(&e, 0, AED_C_CALLSIGN), "Second");
    T_EQ_INT(aed_move(&e, 0), -1);
    aed_mark_all(&e);
    T_EQ_INT(aed_move(&e, 1), -1);
    T_EQ_INT((long long)aed_count(&e), 5);
    T_CASE("sorting changes only what is shown");
    SET(&e, 1, AED_C_CALLSIGN, "EIN10");
    SET(&e, 2, AED_C_CALLSIGN, "BAW7");
    aed_go(&e, 2, 0, 0);
    {
        size_t n = e.npast;
        aed_sort(&e, AED_C_CALLSIGN, 0);
        T_EQ_INT((long long)e.nview, 5);
        T_EQ_STR(get(&e, 0, AED_C_CALLSIGN), "BAW7");
        T_EQ_STR(get(&e, 1, AED_C_CALLSIGN), "EIN3");
        T_EQ_STR(get(&e, 4, AED_C_CALLSIGN), "EIN10"); /* by number, not letter by letter */
        T_EQ_INT((long long)e.cur, 0);                  /* the cursor stays with its aircraft */
        T_EQ_INT((long long)e.npast, (long long)n);
        T_EQ_STR(e.d.e[1].ac.callsign, "EIN10");
        T_CASE("a row that is edited stays where it is");
        SET(&e, 0, AED_C_CALLSIGN, "ZZZ1");
        T_EQ_STR(get(&e, 0, AED_C_CALLSIGN), "ZZZ1");
        T_EQ_INT(aed_undo(&e), 0);
        T_EQ_STR(get(&e, 0, AED_C_CALLSIGN), "BAW7");
        aed_sort(&e, AED_C_CALLSIGN, 1);
        T_EQ_STR(get(&e, 0, AED_C_CALLSIGN), "EIN10");
        T_CASE("a new one comes below the current one, also when sorted");
        aed_go(&e, 1, 0, 0);
        T_EQ_INT(aed_new(&e, no_why, sizeof no_why), 0);
        T_EQ_INT((long long)e.cur, 2);
        T_EQ_INT(aed_undo(&e), 0);
        T_CASE("until the file is to be sorted");
        T_EQ_INT(aed_sort_apply(&e), 0);
        T_EQ_STR(get(&e, 0, AED_C_CALLSIGN), "Second");
        T_EQ_STR(e.d.e[1].ac.callsign, "EIN10");
        T_EQ_STR(e.d.e[5].ac.callsign, "BAW7");
        there_and_back(&e, T(gui_scenario_undo_sort));
        T_EQ_INT(aed_undo(&e), 0);
        T_EQ_STR(e.d.e[2].ac.callsign, "BAW7");
    }
    T_CASE("search");
    aed_go(&e, 0, 0, 0);
    T_EQ_INT(aed_search(&e, "ein5", 0), 1);
    T_EQ_STR(get(&e, e.cur, AED_C_CALLSIGN), "EIN5");
    T_EQ_INT(aed_search(&e, "nobody", 0), 0);
    aed_next_callsign(&e, "EIN5", z);
    T_EQ_STR(z, "EIN6");
    aed_next_callsign(&e, "EIABC", z);
    T_EQ_STR(z, "EIABC");
    aed_free(&e);

    some(&e, 3);
    T_CASE("copy and paste rows: they lose nothing");
    SET(&e, 1, AED_C_AFTER, "2:00");
    SET(&e, 1, AED_C_DO, "taxi a 27");
    aed_go(&e, 1, 0, 0);
    aed_go(&e, 2, 0, 1);
    buf_init(&b, 1u << 20);
    T_EQ_INT(aed_copy(&e, &b), 0);
    T_ASSERT(b.len > 60);
    T_EQ_INT(aed_paste(&e, buf_slice(&b), why, sizeof why), 2);
    T_EQ_INT((long long)e.nview, 5);
    T_EQ_STR(get(&e, 3, AED_C_CALLSIGN), "EIN4");
    T_EQ_STR(get(&e, 3, AED_C_AFTER), "2:00");
    T_EQ_STR(get(&e, 3, AED_C_PLACE), "102"); /* where it was: the problem shows */
    T_EQ_INT((long long)e.nmark, 2);
    there_and_back(&e, said(TN(gui_scenario_undo_paste, 2), 2));
    T_CASE("into another program and back: as an aircraft file has them");
    {
        aed f;
        begin(&f);
        T_EQ_INT(aed_paste(&f, buf_slice(&b), why, sizeof why), aed_count(&f) == 2 ? (int)f.d.n : -2);
        T_EQ_INT((long long)aed_count(&f), 2);
        T_EQ_STR(f.d.e[f.d.n - 1u].ac.callsign, "EIN3");
        aed_free(&f);
    }
    T_CASE("columns from a spreadsheet");
    T_EQ_INT(aed_paste(&e, slice_cstr("BAW22\tA320\tJ\tI\tEGLL\tEITT\t24000\tDCT\t/v/\t2201\tN\t53.42\t-6.5\t3000\t180\t90\n"
                                     "BAW22\tA320\tJ\tI\tEGLL\tEITT\t24000\tDCT\t/v/\t2202\tN\t53.42\t-6.6\t3000\t180\t90\n"),
                       why, sizeof why), 2);
    T_EQ_STR(get(&e, e.cur, AED_C_CALLSIGN), "BAW22");
    T_EQ_STR(get(&e, e.cur + 1u, AED_C_CALLSIGN), "BAW23");
    T_CASE("other text goes into cells");
    aed_go(&e, 0, AED_C_ROUTE, 0);
    T_EQ_INT(aed_paste(&e, slice_cstr("nevri\n"), why, sizeof why), 1);
    T_EQ_STR(get(&e, 0, AED_C_ROUTE), "NEVRI");
    aed_go(&e, 1, AED_C_ROUTE, 1);
    T_EQ_INT(aed_paste(&e, slice_cstr("dct"), why, sizeof why), 2);
    T_EQ_STR(get(&e, 1, AED_C_ROUTE), "DCT");
    aed_go(&e, 0, AED_C_SQUAWK, 0);
    T_EQ_INT(aed_paste(&e, slice_cstr("hello"), why, sizeof why), -1);
    T_CASE("a cell by itself");
    buf_reset(&b);
    aed_go(&e, 0, AED_C_TYPE, 0);
    T_EQ_INT(aed_copy(&e, &b), 0);
    T_EQ_SLICE(buf_slice(&b), "A320");
    buf_free(&b);
    T_CASE("a hundred more: the table is as long as it is");
    for (i = 0; i < 100; i++)
        T_EQ_INT(aed_new(&e, no_why, sizeof no_why), 0);
    T_EQ_INT((long long)aed_count(&e), 107);
    for (i = 0; i < 100; i++)
        T_EQ_INT(aed_undo(&e), 0);
    T_EQ_INT((long long)aed_count(&e), 7);
    aed_free(&e);
}

static void places(void)
{
    aed e;
    const sbx_acdef *d;
    sbx_pt h;
    some(&e, 3);
    T_CASE("places in words");
    SET(&e, 0, AED_C_PLACE, "final 27 8");
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "final 27 8 NM");
    SET(&e, 0, AED_C_PLACE, "27 6.5nm 160kt");
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "final 27 6.5 NM 160 kt");
    SET(&e, 0, AED_C_PLACE, "radial 200 6 NM 1500 ft");
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "radial 200 6 NM 1500 ft");
    SET(&e, 0, AED_C_PLACE, "radial 90 4");
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "radial 90 4 NM 1200 ft"); /* pattern altitude */
    SET(&e, 0, AED_C_PLACE, "53.42 -6.3 1500 ft 90 kt 270");
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "53.42000 -6.30000 1500 ft 90 kt 270\xc2\xb0");
    SET(&e, 0, AED_C_PLACE, "Final 09 3");
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "final 9 3 NM");
    SET(&e, 0, AED_C_PLACE, "stand 107");
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "107");
    REFUSED(&e, 0, AED_C_PLACE, "final 28 5");
    REFUSED(&e, 0, AED_C_PLACE, "final 27");
    REFUSED(&e, 0, AED_C_PLACE, "final 27 500");
    REFUSED(&e, 0, AED_C_PLACE, "radial 400 5");
    SET(&e, 0, AED_C_PLACE, "fix lumix-20");
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "fix LUMIX 20 NM");
    SET(&e, 0, AED_C_PLACE, "LUMIX-20 9000ft");
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "fix LUMIX 20 NM 9000 ft");
    SET(&e, 0, AED_C_PLACE, "Route 40%");
    d = aed_aircraft(&e, 0);
    T_ASSERT(d->at == SBX_AT_ROUTE && fabs(d->at_nm - 40.0) < 1e-9 && !d->have_alt && !d->resolved && d->at_name[0] == '\0');
    SET(&e, 0, AED_C_PLACE, "12.5% 250 kt");
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "route 12.5% 250 kt");
    REFUSED(&e, 0, AED_C_PLACE, "route 140%");
    REFUSED(&e, 0, AED_C_PLACE, "route");
    REFUSED(&e, 0, AED_C_PLACE, "fix LUMIX-900");
    REFUSED(&e, 0, AED_C_PLACE, "LUMIX+");
    REFUSED(&e, 0, AED_C_PLACE, "-20");
    REFUSED(&e, 0, AED_C_PLACE, "fix");
    REFUSED(&e, 0, AED_C_PLACE, "over there");
    T_CASE("what it says is what it reads");
    {
        static const char *const words[] = {"final 9 12.5 NM", "final 27 8 NM 3000 ft 180 kt", "radial 45 10 NM 4000 ft 120 kt",
                                            "fix LUMIX", "fix LUMIX 5 NM 9000 ft 250 kt",
                                            "fix LUMIX+5", "fix XXDB+30 9000 ft 250 kt", "fix LUMIX 480 NM", "route 40%", "route 7.5% 31000 ft",
                                            "53.40000 -6.20000 2000 ft 110 kt 45\xc2\xb0", "G1"};
        size_t i;
        for (i = 0; i < sizeof words / sizeof words[0]; i++) {
            SET(&e, 1, AED_C_PLACE, words[i]);
            T_EQ_STR(get(&e, 1, AED_C_PLACE), words[i]);
        }
    }
    T_CASE("a final is worked out with the airport");
    SET(&e, 0, AED_C_PLACE, "final 27 5");
    aed_update(&e);
    d = aed_aircraft(&e, 0);
    T_ASSERT(d->resolved && d->pos.lon > -6.27 && d->alt_ft > 1000.0 && d->alt_ft < 2500.0 && d->speed_kt > 90.0);
    T_ASSERT(fabs(d->heading - 273.0) < 1.0);
    T_CASE("a duplicate of one on final is behind the last there, as far apart as those are");
    {
        size_t had = e.nview, r = e.cur;
        SET(&e, r, AED_C_PLACE, "final 27 8");
        T_EQ_INT(aed_duplicate(&e, no_why, sizeof no_why), 0);
        T_EQ_STR(get(&e, e.cur, AED_C_PLACE), "final 27 13 NM");
        SET(&e, e.cur, AED_C_PLACE, "final 27 12");
        T_EQ_INT(aed_duplicate(&e, no_why, sizeof no_why), 0);
        T_EQ_STR(get(&e, e.cur, AED_C_PLACE), "final 27 16 NM");
        aed_go(&e, r, 0, 0); /* of the first one: behind all the same */
        T_EQ_INT(aed_duplicate(&e, no_why, sizeof no_why), 0);
        T_EQ_STR(get(&e, e.cur, AED_C_PLACE), "final 27 20 NM");
        SET(&e, e.cur, AED_C_AFTER, "5:00"); /* at another time there is room */
        T_EQ_INT(aed_duplicate(&e, no_why, sizeof no_why), 0);
        T_EQ_STR(get(&e, e.cur, AED_C_PLACE), "final 27 25 NM");
        while (e.nview > had)
            T_EQ_INT(aed_undo(&e), 0);
        T_EQ_INT(aed_undo(&e), 0);
        aed_go(&e, r, 0, 0);
    }
    T_CASE("on its route: a duplicate is behind it, and several are one behind the other");
    {
        size_t had = e.nview;
        int k;
        aed_go(&e, 0, AED_C_PLACE, 0);
        SET(&e, 0, AED_C_ROUTE, "SOKRA UX14 LUMIX LUMI2R");
        T_EQ_INT(aed_place_way(&e, "lumix+5", 0, no_why, sizeof no_why), 0);
        T_EQ_STR(get(&e, 0, AED_C_PLACE), "fix LUMIX+5");
        T_EQ_INT(aed_set_alt(&e, 24000), 0);
        T_EQ_INT(aed_place_way(&e, "LUMIX-3", 0, no_why, sizeof no_why), 0); /* what was said about the altitude stays */
        T_EQ_STR(get(&e, 0, AED_C_PLACE), "fix LUMIX 3 NM 24000 ft");
        T_EQ_INT(aed_set_alt(&e, AED_AUTO), 0);
        T_EQ_STR(get(&e, 0, AED_C_PLACE), "fix LUMIX 3 NM");
        for (k = 0; k < 2; k++)
            T_EQ_INT(aed_duplicate(&e, no_why, sizeof no_why), 0);
        T_EQ_STR(get(&e, 1, AED_C_PLACE), "fix LUMIX 8 NM");
        T_EQ_STR(get(&e, 2, AED_C_PLACE), "fix LUMIX 13 NM");
        aed_go(&e, 0, AED_C_PLACE, 0);
        aed_go(&e, 2, AED_C_PLACE, 1);
        T_EQ_INT(aed_place_way(&e, "XXDB-60", 12, no_why, sizeof no_why), 0);
        T_EQ_STR(get(&e, 0, AED_C_PLACE), "fix XXDB 60 NM");
        T_EQ_STR(get(&e, 1, AED_C_PLACE), "fix XXDB 72 NM");
        T_EQ_STR(get(&e, 2, AED_C_PLACE), "fix XXDB 84 NM");
        T_EQ_INT(aed_place_way(&e, "XXDB-490", 12, no_why, sizeof no_why), -1);
        T_EQ_INT(aed_place_way(&e, "LUMIX?", 0, no_why, sizeof no_why), -1);
        while (e.nview > had)
            T_EQ_INT(aed_undo(&e), 0);
        aed_go(&e, 0, AED_C_PLACE, 0);
        SET(&e, 0, AED_C_PLACE, "final 27 5");
        aed_update(&e);
    }
    T_CASE("by the controls: distance is one step while it is dragged");
    aed_go(&e, 0, AED_C_PLACE, 0);
    {
        size_t n;
        aed_seal(&e);
        n = e.npast;
        T_EQ_INT(aed_place_final(&e, "27", 6, 0, why, sizeof why), 0);
        T_EQ_INT(aed_place_final(&e, "27", 7, 0, why, sizeof why), 0);
        T_EQ_INT(aed_place_final(&e, "27", 8, 0, why, sizeof why), 0);
        aed_seal(&e);
        T_EQ_INT((long long)e.npast, (long long)n + 1);
        T_EQ_INT(aed_set_alt(&e, 4000), 0);
        T_EQ_INT(aed_set_speed(&e, 200), 0);
        T_EQ_STR(get(&e, 0, AED_C_PLACE), "final 27 8 NM 4000 ft 200 kt");
        T_EQ_INT(aed_place_final(&e, "27", 9, 0, why, sizeof why), 0);
        T_EQ_STR(get(&e, 0, AED_C_PLACE), "final 27 9 NM 4000 ft 200 kt");
        T_EQ_INT(aed_set_alt(&e, AED_AUTO), 0);
        T_EQ_INT(aed_set_speed(&e, AED_AUTO), 0);
        T_EQ_STR(get(&e, 0, AED_C_PLACE), "final 27 9 NM");
        T_EQ_INT(aed_place_final(&e, "30", 9, 0, why, sizeof why), -1);
        T_EQ_INT(aed_place_radial(&e, 180, 5, 2000, why, sizeof why), 0);
        T_EQ_STR(get(&e, 0, AED_C_PLACE), "radial 180 5 NM 2000 ft");
        there_and_back(&e, T(gui_scenario_undo_place));
    }
    T_CASE("stands: who is on them");
    aed_mark_none(&e);
    T_EQ_INT(aed_place_stand(&e, "101", why, sizeof why), 0);
    T_EQ_INT((long long)aed_on_stand(&e, "101", -1), 0);
    T_EQ_INT((long long)aed_on_stand(&e, "101", 0), -1);
    aed_mark_all(&e);
    T_EQ_INT(aed_place_stand(&e, "106", why, sizeof why), 0);
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "106");
    T_EQ_STR(get(&e, 1, AED_C_PLACE), "107");
    T_EQ_STR(get(&e, 2, AED_C_PLACE), "108");
    T_EQ_INT(aed_place_stand(&e, "nowhere", why, sizeof why), -1);
    aed_mark_none(&e);

    T_CASE("on the map: dragged off its stand it is free, near a stand it takes it");
    aed_update(&e);
    aed_go(&e, 2, 0, 0);
    T_EQ_INT((long long)aed_hit(&e, ft(-1200, 250), TOL), 0);
    T_EQ_INT(aed_press(&e, ft(-1200, 250), TOL, 0), AED_D_WAIT);
    T_EQ_INT((long long)e.cur, 0);
    T_EQ_INT(aed_drag(&e, ft(-1000, 300), TOL, 0), AED_D_MOVE);
    T_EQ_INT(e.spot.at, SBX_AT_POSITION);
    T_EQ_INT(aed_drag(&e, ft(-1190, -990), TOL, 0), AED_D_MOVE);
    T_EQ_INT(e.spot.at, SBX_AT_PARKING);
    aed_release(&e);
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "101");
    there_and_back(&e, T(gui_scenario_undo_move));
    T_CASE("freely it stays where it is put");
    (void)aed_press(&e, ft(-1200, -1000), TOL, 0);
    (void)aed_drag(&e, ft(-1190, -740), TOL, 1);
    aed_release(&e);
    T_EQ_INT(aed_aircraft(&e, 0)->at, SBX_AT_POSITION);
    T_CASE("onto a final");
    (void)aed_press(&e, ft(-1190, -740), TOL, 0);
    (void)aed_drag(&e, ft(20, 4000 + 5 * 6076), TOL, 0);
    T_EQ_INT(e.spot.at, SBX_AT_FINAL);
    aed_release(&e);
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "final 27 5 NM");
    T_CASE("the handle turns a free one");
    T_EQ_INT(aed_place_at(&e, ft(3000, 3000)), 0);
    aed_seal(&e);
    T_EQ_INT(aed_handle(&e, TOL, &h), 1);
    T_EQ_INT(aed_press(&e, h, TOL, 0), AED_D_WAIT);
    T_EQ_INT(aed_drag(&e, ft(3000, 5000), TOL, 0), AED_D_TURN);
    aed_release(&e);
    T_ASSERT(fabs(aed_aircraft(&e, 0)->heading - 93.0) < 0.6); /* east is 093 magnetic */
    there_and_back(&e, T(gui_scenario_undo_turn));
    T_EQ_INT(aed_set_heading(&e, 0), 0);
    T_ASSERT(aed_aircraft(&e, 0)->heading == 360.0);
    T_CASE("Escape gives a drag up");
    {
        unsigned long rev;
        aed_seal(&e);
        rev = e.rev;
        (void)aed_press(&e, ft(3000, 3000), TOL, 0);
        (void)aed_drag(&e, ft(4000, 3000), TOL, 0);
        T_EQ_INT(aed_cancel(&e), 1);
        T_EQ_INT((long long)e.rev, (long long)rev);
        aed_update(&e);
        T_ASSERT(sbx_dist_ft(aed_aircraft(&e, 0)->pos, ft(3000, 3000)) < 1.0);
    }
    T_CASE("nothing there: the map moves");
    T_EQ_INT(aed_press(&e, ft(9000, 9000), TOL, 0), AED_D_PAN);
    aed_release(&e);
    T_CASE("Shift: this one too");
    aed_update(&e);
    (void)aed_press(&e, ft(-1200, 500), TOL, 1);
    aed_release(&e);
    T_EQ_INT((long long)e.nmark, 1);
    T_CASE("the airport changes: places by name follow");
    {
        sbx_apt a;
        int i;
        airport(&a);
        i = sbx_apt_find(&a, SBX_PARKING, "107", NULL);
        a.s[i].pt[0] = ft(-1500, 600);
        T_EQ_INT(aed_set_airport(&e, &a), 0);
        aed_update(&e);
        T_ASSERT(sbx_dist_ft(aed_aircraft(&e, 1)->pos, ft(-1500, 600)) < 1.0);
        sbx_apt_remove(&a, (size_t)i);
        T_EQ_INT(aed_set_airport(&e, &a), 0);
        aed_check(&e);
        T_ASSERT(e.issues.n >= 1);
        T_EQ_STR(get(&e, 1, AED_C_PLACE), "107"); /* it says still where it was to be */
        sbx_apt_free(&a);
    }
    T_CASE("without an airport names are taken as they are");
    T_EQ_INT(aed_set_airport(&e, NULL), 0);
    SET(&e, 1, AED_C_PLACE, "B22");
    T_EQ_STR(get(&e, 1, AED_C_PLACE), "B22");
    aed_free(&e);
}

static int issue(aed *e, int code, sbx_issue *out)
{
    size_t i;
    aed_check(e);
    for (i = 0; i < e->issues.n; i++)
        if (e->issues.v[i].code == code) {
            *out = e->issues.v[i];
            return 1;
        }
    return 0;
}

static void problems(void)
{
    aed e;
    sbx_issue i;
    char label[AED_LABEL];
    some(&e, 4);
    T_CASE("two on one stand: the second one moves");
    aed_check(&e);
    T_EQ_INT((long long)e.issues.n, 0);
    SET(&e, 1, AED_C_PLACE, "101");
    T_ASSERT(issue(&e, SBX_I_SAME_SPOT, &i));
    T_EQ_INT(aed_fix_label(&e, &i, label, sizeof label), 1);
    T_EQ_STR(label, said(T(gui_scenario_fix_move_to), "102"));
    T_EQ_INT(aed_fix(&e, &i), 0);
    T_EQ_STR(get(&e, 1, AED_C_PLACE), "102");
    there_and_back(&e, T(gui_scenario_undo_fix));
    T_EQ_INT(aed_fix(&e, &i), -1); /* gone */
    T_CASE("a command that does not exist leads to the cell");
    SET(&e, 2, AED_C_DO, "tacksi a");
    T_ASSERT(issue(&e, SBX_I_COMMAND, &i));
    T_EQ_INT(aed_fix(&e, &i), 1);
    T_ASSERT(e.cur == 2 && e.col == AED_C_DO);
    T_CASE("another airport");
    T_EQ_INT(aed_set_head(&e, AED_F_AIRPORT, "EGLL", why, sizeof why), 0);
    T_ASSERT(issue(&e, SBX_I_AIRPORT, &i));
    T_EQ_INT(aed_fix(&e, &i), 0);
    T_EQ_STR(e.head.airport, "EITT");
    T_CASE("everything at once is one step");
    SET(&e, 1, AED_C_PLACE, "101");
    SET(&e, 3, AED_C_PLACE, "101");
    {
        size_t n;
        aed_seal(&e);
        aed_mark_saved(&e);
        T_EQ_INT(aed_changes(&e), 0);
        T_EQ_INT(aed_fix_kind(&e, SBX_I_SPEED), 0);
        T_EQ_INT(aed_changes(&e), 0);
        T_EQ_INT(aed_fix_kind(&e, SBX_I_SAME_SPOT), 2);
        T_EQ_INT(aed_changes(&e), 1);
        T_EQ_INT(aed_undo(&e), 0);
        T_EQ_INT(aed_changes(&e), 0);
        n = e.npast;
        T_EQ_INT(aed_fix_all(&e), 2);
        T_EQ_INT((long long)e.npast, (long long)n + 1);
        T_ASSERT(!issue(&e, SBX_I_SAME_SPOT, &i));
        there_and_back(&e, T(gui_scenario_undo_fix_many));
    }
    aed_free(&e);
}

static void dozens(void)
{
    aed e;
    aed_gen g;
    sbx_air a, b;
    size_t i, k;
    begin(&e);
    T_CASE("departures: one to a stand, the same again");
    aed_gen_defaults(&e, AED_G_DEPARTURES, &g);
    g.count = 6;
    T_EQ_INT(aed_generate(&e, &g, &a, why, sizeof why), 0);
    T_EQ_INT((long long)a.n, 6);
    T_EQ_INT(aed_generate(&e, &g, &b, why, sizeof why), 0);
    T_ASSERT(sbx_air_equal(&a, &b));
    sbx_air_free(&b);
    for (i = 0; i < a.n; i++) {
        T_EQ_INT(a.e[i].ac.at, SBX_AT_PARKING);
        T_EQ_STR(a.e[i].ac.dep, "EITT");
        for (k = 0; k < i; k++)
            T_ASSERT(strcmp(a.e[i].ac.at_name, a.e[k].ac.at_name) != 0 && strcmp(a.e[i].ac.callsign, a.e[k].ac.callsign) != 0);
        if (a.e[i].ac.at_name[0] == 'G')
            T_ASSERT(a.e[i].ac.engine != 'J' || strncmp(a.e[i].ac.callsign, "EI", 2) == 0);
    }
    T_EQ_INT(aed_take(&e, &a, "Departures"), 0);
    sbx_air_free(&a);
    T_EQ_INT((long long)e.nview, 7);
    T_EQ_INT((long long)e.nmark, 6);
    T_ASSERT(aed_aircraft(&e, 0) == NULL);
    aed_check(&e);
    T_EQ_INT((long long)e.issues.n, 0);
    there_and_back(&e, said(TN(gui_scenario_undo_add_many, 6), 6));
    T_CASE("only what there is room for");
    g.count = 40;
    T_EQ_INT(aed_generate(&e, &g, &a, why, sizeof why), 0);
    T_ASSERT(a.n > 0 && a.n <= 4);
    T_EQ_INT(aed_take(&e, &a, ""), 0);
    sbx_air_free(&a);
    T_CASE("arrivals: in a line, or one after another");
    aed_gen_defaults(&e, AED_G_ARRIVALS, &g);
    T_ASSERT(g.runway[0] != '\0');
    memcpy(g.runway, "27", 3);
    memcpy(g.airlines, "ein, ryr", 9);
    memcpy(g.types, "a320", 5);
    memcpy(g.places, "EGLL", 5);
    g.squawk = 4376;
    T_EQ_INT(aed_generate(&e, &g, &a, why, sizeof why), 0);
    T_EQ_INT((long long)a.n, 6);
    T_ASSERT(a.e[2].ac.at == SBX_AT_FINAL && fabs(a.e[2].ac.at_nm - 18.0) < 1e-9);
    T_EQ_STR(a.e[2].ac.type, "A320");
    T_EQ_STR(a.e[2].ac.dep, "EGLL");
    T_EQ_STR(a.e[2].ac.arr, "EITT");
    T_EQ_INT(a.e[1].ac.squawk, 4377);
    T_EQ_INT(a.e[2].ac.squawk, 4400);
    sbx_air_free(&a);
    g.all_there = 0;
    T_EQ_INT(aed_generate(&e, &g, &a, why, sizeof why), 0);
    T_ASSERT(a.e[0].ac.delay_s == 0 && a.e[1].ac.delay_s > 60 && a.e[2].ac.delay_s >= 2 * a.e[1].ac.delay_s - 1);
    T_ASSERT(a.e[5].ac.at_nm == g.first_nm);
    T_EQ_INT(aed_take(&e, &a, "Arrivals 27"), 0);
    sbx_air_free(&a);
    T_CASE("the pattern");
    aed_gen_defaults(&e, AED_G_PATTERN, &g);
    T_EQ_STR(g.runway, "27"); /* the one that is used */
    T_EQ_INT(aed_generate(&e, &g, &a, why, sizeof why), 0);
    T_EQ_INT((long long)a.n, 3);
    T_EQ_INT((long long)a.e[1].ac.ncmd, 2);
    T_EQ_STR(a.e[1].ac.cmd[0], "eld 27");
    T_EQ_STR(a.e[1].ac.cmd[1], "tg");
    T_EQ_INT(a.e[1].ac.rules, 'V');
    T_EQ_INT(aed_take(&e, &a, NULL), 0);
    sbx_air_free(&a);
    aed_check(&e);
    for (i = 0; i < e.issues.n; i++)
        t_fail(__FILE__, __LINE__, "%s", e.issues.v[i].text);
    T_CASE("what cannot be");
    aed_gen_defaults(&e, AED_G_ARRIVALS, &g);
#define NOT(set)                                                                                                     \
    do {                                                                                                             \
        aed_gen was = g;                                                                                             \
        set;                                                                                                         \
        why[0] = '\0';                                                                                               \
        T_EQ_INT(aed_generate(&e, &g, &a, why, sizeof why), -1);                                                     \
        T_ASSERT(why[0] != '\0' && a.n == 0);                                                                        \
        g = was;                                                                                                     \
    } while (0)
    NOT(g.count = 0);
    NOT(g.count = 90);
    NOT(memcpy(g.runway, "33", 3));
    NOT(g.runway[0] = '\0');
    NOT(memcpy(g.types, "A320 ZZZZ", 10));
    NOT(memcpy(g.airlines, "EINN", 5));
    NOT(memcpy(g.places, "LONDON", 7));
    NOT(g.jets = g.turboprops = g.props = 0);
    NOT(g.first_nm = 0.0);
    g.kind = AED_G_DEPARTURES;
    NOT(g.count = 5); /* all stands are taken by now */
    aed_free(&e);
    T_CASE("no airport");
    aed_init(&e);
    aed_gen_defaults(&e, AED_G_DEPARTURES, &g);
    T_EQ_INT(aed_generate(&e, &g, &a, why, sizeof why), -1);
    aed_free(&e);
}

static void files(void)
{
    static const char text[] = "; Morning rush\r\n;\r\nEIN1:A320:J:I:EITT:EGLL:24000:DCT:/v/:2201:S:53.4167:-6.2846:200:0:180 ; gate\r\n"
                               "\r\n; second wave\r\n;@ delay=120\r\nRYR2:B738:J:I:EITT:LFPG:35000:DCT::0000:S:53.4167:-6.2835:200:0:180\r\n";
    aed e;
    sbx_air d;
    sbx_issues bad;
    buf b;
    T_CASE("a hand-written file: its comments survive");
    begin(&e);
    sbx_issues_init(&bad);
    T_EQ_INT(sbx_air_read(slice_cstr(text), &d, &bad), 0);
    T_EQ_INT((long long)bad.n, 0);
    aed_reset(&e, &d, 1);
    T_ASSERT(!aed_dirty(&e));
    T_EQ_INT((long long)aed_count(&e), 2);
    T_EQ_INT(aed_unnamed(&e), 2);
    SET(&e, e.nview - 1u, AED_C_ARR, "EHAM");
    T_EQ_INT(aed_document(&e, &d), 0);
    buf_init(&b, 1u << 20);
    T_EQ_INT(sbx_air_write(&d, &b, NULL), 0);
    buf_putc(&b, '\0');
    T_ASSERT(!b.err && strstr(b.p, "; Morning rush\r\n") != NULL && strstr(b.p, "; second wave\r\n") != NULL);
    T_ASSERT(strstr(b.p, "delay=120") != NULL && strstr(b.p, "EHAM") != NULL && strstr(b.p, "gate") != NULL);
    buf_free(&b);
    sbx_air_free(&d);
    sbx_issues_free(&bad);
    aed_free(&e);
}

/* The document as a file of openfsd's. */
static void written(const aed *e, buf *b)
{
    sbx_air d;
    buf_reset(b);
    T_EQ_INT(aed_document(e, &d), 0);
    T_EQ_INT(sbx_scenario_write(&d, b), 0);
    buf_putc(b, '\0');
    T_ASSERT(!b->err);
    sbx_air_free(&d);
}

/* What a file did not say, it does not say after another aircraft was changed, with or without its airport. */
/* Whatever is typed anywhere, and taken: the document is as it will be read from its file. */
static void typed_texts(void)
{
    static const char *const T[] = {"  x", "x  ", " x\t", "a  b", " ", "", "x\n\n", "\n\nx", "a  \nb ", "\xc3\xa9t\xc3\xa9 ", "\x01", "x\x01\x1b", "x\x01y", "\x7f", "\tx\ty\n\t", "a:b", "; x", ";", "\"q\\", "a;b; ;c",
                                    "taxi a ;; hold", "[x]", "{\"a\":1}", "0", "-1", "00012", "1200 ", "EIN1 ", "n/a", "/v/", "  /v/  x"};
    aed e;
    size_t i, row;
    int c;
    begin(&e);
    T_EQ_INT(aed_new(&e, no_why, sizeof no_why), 0);
    T_EQ_INT(aed_new_heading(&e, "Heading", no_why, sizeof no_why), 0);
    for (i = 0; i < sizeof T / sizeof T[0]; i++)
        for (c = 0; c < (int)AED_COLS + 3; c++) {
            sbx_air d, back;
            buf b;
            for (row = 0; row < e.nview; row++)
                if (c < (int)AED_COLS && (e.d.e[row].is_ac || strspn(T[i], " \x01\x7f") < strlen(T[i]))) /* an empty heading is in the table only */
                    (void)aed_set(&e, row, (aed_col)c, T[i], no_why, sizeof no_why);
            if (c >= (int)AED_COLS)
                (void)aed_set_head(&e, (aed_field)(c - (int)AED_COLS), T[i], no_why, sizeof no_why);
            aed_update(&e);
            T_EQ_INT(aed_document(&e, &d), 0);
            buf_init(&b, SBX_FILE_MAX);
            T_EQ_INT(sbx_scenario_write(&d, &b), 0);
            T_EQ_INT(sbx_scenario_read(buf_slice(&b), &back, NULL, NULL), 0);
            T_CASE("a text as typed, column by column, then the scenario's own");
            t_checks++;
            if (!sbx_air_equal(&d, &back))
                t_fail(__FILE__, __LINE__, "\"%s\" in column %d is another one in the file", T[i], c);
            sbx_air_free(&d);
            sbx_air_free(&back);
            buf_free(&b);
        }
    aed_free(&e);
}

static void left_open(void)
{
    static const char text[] =
        "{\"format\": \"openfsd scenario\", \"version\": 1, \"airport\": \"EITT\", \"aircraft\": ["
        "{\"notes\": \"First wave\", \"colour\": \"red\"},"
        "{\"callsign\": \"EIN1\", \"at\": {\"position\": [53.42, -6.27]}, \"plan\": {\"to\": \"EGLL\"}},"
        "{\"callsign\": \"EIN2\", \"type\": \"A320\", \"at\": {\"stand\": \"101\"}}]}";
    static const char same[] = "{\"callsign\": \"EIN1\", \"at\": {\"position\": [53.42, -6.27]}, \"plan\": {\"to\": \"EGLL\"}}";
    int with;
    T_CASE("what a file leaves open stays open");
    for (with = 0; with < 2; with++) {
        aed e;
        sbx_air d;
        buf b;
        size_t one;
        if (with)
            begin(&e);
        else
            aed_init(&e);
        T_EQ_INT(sbx_scenario_read(slice_cstr(text), &d, NULL, NULL), 0);
        aed_reset(&e, &d, 1);
        aed_update(&e);
        aed_check(&e);
        one = e.nview - 2u;
        buf_init(&b, 1u << 16);
        SET(&e, e.nview - 1u, AED_C_ARR, "EHAM");
        aed_update(&e);
        written(&e, &b);
        T_ASSERT(b.p != NULL && strstr(b.p, same) != NULL && strstr(b.p, "{\"notes\": \"First wave\", \"colour\": \"red\"}") != NULL);
        T_EQ_STR(get(&e, one, AED_C_PLACE), "53.42000 -6.27000 360\xc2\xb0");
        SET(&e, one, AED_C_PLACE, "53.43 -6.28 360\xc2\xb0"); /* it moves, and is on the ground as before */
        aed_update(&e);
        written(&e, &b);
        T_ASSERT(strstr(b.p, "\"at\": {\"position\": [53.43, -6.28]}") != NULL);
        aed_go(&e, one, -1, 0);
        T_EQ_INT(aed_set_alt(&e, 0.0), 0); /* somebody says it, also when it is that already */
        aed_update(&e);
        written(&e, &b);
        T_ASSERT(strstr(b.p, "\"at\": {\"position\": [53.43, -6.28], \"altitude\": 0}") != NULL);
        T_EQ_INT(aed_set_alt(&e, AED_AUTO), 0); /* the field is empty again */
        aed_update(&e);
        T_ASSERT(e.d.e[1].ac.alt_ft == (with ? 200.0 : 0.0));
        written(&e, &b);
        T_ASSERT(strstr(b.p, "\"at\": {\"position\": [53.43, -6.28]}") != NULL);
        SET(&e, one, AED_C_TYPE, "C172");
        SET(&e, one, AED_C_RULES, "VFR");
        written(&e, &b);
        T_ASSERT(strstr(b.p, "\"type\": \"C172\", \"at\"") != NULL && strstr(b.p, "{\"rules\": \"VFR\", \"to\"") != NULL);
        buf_free(&b);
        aed_free(&e);
    }
    T_CASE("nobody says where a new one is, nor how high: the file does not either, whenever the airport comes");
    for (with = 0; with < 2; with++) {
        aed e;
        buf b, c;
        if (with)
            begin(&e);
        else
            aed_init(&e);
        T_EQ_INT(aed_new(&e, no_why, sizeof no_why), 0);
        aed_update(&e);
        buf_init(&b, 1u << 16);
        buf_init(&c, 1u << 16);
        written(&e, &b);
        T_ASSERT(b.p != NULL && strstr(b.p, "altitude") == NULL && strstr(b.p, "speed") == NULL);
        T_EQ_INT(aed_undo(&e), 0);
        T_EQ_INT(aed_redo(&e), 0);
        aed_update(&e);
        written(&e, &c);
        T_ASSERT(c.p != NULL && strcmp(b.p, c.p) == 0);
        if (!with) {
            sbx_apt airp;
            airport(&airp);
            T_EQ_INT(aed_set_airport(&e, &airp), 0);
            sbx_apt_free(&airp);
        }
        aed_update(&e);
        T_ASSERT(e.d.e[0].ac.alt_ft == 200.0); /* on the ground, wherever that is */
        buf_free(&b);
        buf_free(&c);
        aed_free(&e);
    }
}

static void rest(void)
{
    aed e;
    aed_gen g;
    sbx_air a, d;
    sbx_issues bad;
    sbx_issue i;
    sbx_apt t;
    char label[AED_LABEL], z[SBX_CALLSIGN_MAX + 1];
    size_t k;
    static const int codes[] = {SBX_I_CALLSIGN_BAD, SBX_I_CALLSIGN_TWICE, SBX_I_SAME_SPOT, SBX_I_BELOW_FIELD, SBX_I_NO_SURFACE,
                                SBX_I_SPEED, SBX_I_AIRPORT, SBX_I_COMMAND, SBX_I_PLACE, SBX_I_NONE};
    static const char twice[] = "BAW7:A320:J:I:EITT:EGLL:24000:DCT::0000:S:53.4167:-6.2846:200:0:180\r\n"
                                "BAW7:A320:J:I:EITT:EGLL:24000:DCT::0000:S:53.4500:-6.2000:200:0:180\r\n"
                                "BAW8:A320:J:I:EGLL:EITT:24000:DCT::0000:N:53.4300:-6.1000:100:140:270\r\n";
    some(&e, 2);
    T_CASE("a cell is tried before it is set");
    T_EQ_INT(aed_test(&e, 0, AED_C_SQUAWK, "8000", why, sizeof why), -1);
    T_EQ_INT(aed_test(&e, 0, AED_C_SQUAWK, "7000", why, sizeof why), 0);
    T_EQ_INT(aed_test(&e, 9, AED_C_SQUAWK, "7000", why, sizeof why), -1);
    T_EQ_STR(get(&e, 0, AED_C_SQUAWK), "2000");
    T_EQ_STR(aed_col_name(AED_C_DO), T(gui_scenario_col_commands));
    T_CASE("what is open is part of what can be undone, and of what is unsaved");
    aed_mark_saved(&e);
    T_EQ_INT(aed_set_head(&e, AED_F_TITLE, "X", why, sizeof why), 0);
    T_EQ_STR(aed_undo_label(&e), T(gui_scenario_undo_title));
    T_ASSERT(aed_dirty(&e));
    T_EQ_INT(aed_set_head(&e, AED_F_TITLE, "", why, sizeof why), 0);
    T_ASSERT(!aed_dirty(&e));
    aed_seal(&e);
    T_ASSERT(!aed_dirty(&e));
    T_CASE("undo in the middle of a drag gives it up; nothing else is undone");
    aed_update(&e);
    (void)aed_press(&e, aed_aircraft(&e, 0)->pos, TOL, 0);
    (void)aed_drag(&e, ft(2000, 2000), TOL, 0);
    T_EQ_INT(aed_undo(&e), 0);
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "101");
    T_EQ_INT((long long)e.nview, 2);
    T_CASE("a row dragged while its aircraft is deleted elsewhere: nothing");
    aed_release(&e);
    T_CASE("limits");
    {
        char big[AED_CELL + 40];
        memset(big, 'A', sizeof big - 1u);
        big[sizeof big - 1u] = '\0';
        REFUSED(&e, 0, AED_C_ROUTE, big);
        REFUSED(&e, 0, AED_C_REMARKS, big);
        REFUSED(&e, 0, AED_C_NOTE, big);
        REFUSED(&e, 0, AED_C_DO, big);
        REFUSED(&e, 0, AED_C_PLACE, big);
        T_EQ_INT(aed_set_head(&e, AED_F_TITLE, big, why, sizeof why), -1);
        T_EQ_INT(aed_paste(&e, slice_cstr(big), why, sizeof why), -1);
        REFUSED(&e, 0, AED_C_DO, "a;a;a;a;a;a;a;a;a;a;a;a;a;a;a;a;a");
        SET(&e, 0, AED_C_DO, "a;a;a;;a;a;a;a;a;a;a;a;a;a;a;a;a");
        T_EQ_INT(aed_set_command(&e, 0, 16, "b", why, sizeof why), -1);
        T_EQ_INT(aed_set_command(&e, 0, 15, "b", why, sizeof why), 0);
    }
    T_CASE("a callsign that is full of letters gets its number all the same");
    SET(&e, 0, AED_C_CALLSIGN, "ABCDEFGHIJ");
    aed_next_callsign(&e, "ABCDEFGHIJ", z);
    T_ASSERT(strlen(z) <= SBX_CALLSIGN_MAX && z[0] == 'A' && strcmp(z, "ABCDEFGHIJ") != 0);
    SET(&e, 0, AED_C_CALLSIGN, "N9999");
    aed_next_callsign(&e, "N9999", z);
    T_EQ_STR(z, "N10000");
    SET(&e, 0, AED_C_CALLSIGN, "N12AB");
    aed_next_callsign(&e, "n12ab", z);
    T_EQ_STR(z, "N13AB");
    T_CASE("places from coordinates get their names in one step");
    SET(&e, 0, AED_C_PLACE, "53.4167 -6.2846");
    T_EQ_INT(aed_unnamed(&e), 1);
    T_ASSERT(aed_name_places(&e) >= 0);
    aed_free(&e);

    T_CASE("a file with a callsign twice, and one below the ground");
    begin(&e);
    sbx_issues_init(&bad);
    T_EQ_INT(sbx_air_read(slice_cstr(twice), &d, &bad), 0);
    sbx_issues_free(&bad);
    airport(&t);
    d.own_airport = malloc(sizeof *d.own_airport);
    if (d.own_airport != NULL)
        T_EQ_INT(sbx_apt_copy(d.own_airport, &t), 0);
    sbx_apt_free(&t);
    aed_reset(&e, &d, 0);
    T_ASSERT(e.head.embed && aed_dirty(&e));
    T_EQ_STR(e.head.airport, "EITT");
    T_ASSERT(issue(&e, SBX_I_CALLSIGN_TWICE, &i));
    T_EQ_INT(aed_fix_label(&e, &i, label, sizeof label), 1);
    T_EQ_STR(label, said(T(gui_scenario_fix_callsign), "BAW9"));
    T_ASSERT(issue(&e, SBX_I_BELOW_FIELD, &i));
    T_ASSERT(aed_fix_all(&e) >= 2);
    T_EQ_STR(get(&e, 1, AED_C_CALLSIGN), "BAW9");
    T_ASSERT(!issue(&e, SBX_I_BELOW_FIELD, &i) && !issue(&e, SBX_I_CALLSIGN_TWICE, &i));
    there_and_back(&e, T(gui_scenario_undo_fix_many));
    T_CASE("an issue that is not of this document does no harm");
    aed_seal(&e);
    for (k = 0; k < sizeof codes / sizeof codes[0]; k++) {
        unsigned long rev = e.rev;
        memset(&i, 0, sizeof i);
        i.code = codes[k];
        i.surface = 55;
        memcpy(i.text, "x", 2);
        T_EQ_INT(aed_fix(&e, &i), -1);
        (void)aed_fix_label(&e, &i, label, sizeof label);
        i.surface = -1;
        (void)aed_fix_label(&e, &i, label, sizeof label);
        i.surface = 0;
        (void)aed_fix_label(&e, &i, label, sizeof label);
        T_EQ_INT((long long)e.rev, (long long)rev);
    }
    T_CASE("the oldest steps go when there are too many");
    for (k = 0; k < AED_UNDO_MAX + 20u; k++)
        SET(&e, 0, AED_C_NOTE, k % 2 ? "a" : "b");
    T_EQ_INT((long long)e.npast, (long long)AED_UNDO_MAX);
    for (k = 0; k < AED_UNDO_MAX; k++)
        T_EQ_INT(aed_undo(&e), 0);
    T_EQ_INT(aed_undo(&e), -1);
    for (k = 0; k < AED_UNDO_MAX; k++)
        T_EQ_INT(aed_redo(&e), 0);
    T_EQ_STR(get(&e, 0, AED_C_NOTE), "a");
    aed_free(&e);

    T_CASE("stands for what they are for");
    begin(&e);
    airport(&t);
    for (k = 0; k < t.ns; k++)
        if (t.s[k].kind == SBX_PARKING)
            t.s[k].use = k % 5 == 0 ? SBX_USE_HELICOPTER : k % 5 == 1 ? SBX_USE_CARGO : k % 5 == 2 ? SBX_USE_MILITARY : k % 5 == 3 ? SBX_USE_GA : 0;
    memcpy(t.icao, "KTTT", 5);
    t.registration[0] = t.jets[0] = t.turboprops[0] = '\0';
    T_EQ_INT(aed_set_airport(&e, &t), 0);
    for (k = 1; k < 30; k++) {
        size_t j;
        aed_gen_defaults(&e, AED_G_DEPARTURES, &g);
        g.seed = (uint32_t)k;
        g.count = 10;
        g.jets = 3;
        g.turboprops = 3;
        g.props = 3;
        g.every_s = 60;
        if (k == 7)
            memcpy(g.types, "B407 C56X DH8D B77W C172", 25);
        if (aed_generate(&e, &g, &a, why, sizeof why) != 0) {
            t_fail(__FILE__, __LINE__, "%s", why);
            continue;
        }
        for (j = 0; j < a.n; j++) {
            const sbx_surface *s = &t.s[sbx_apt_find(&t, SBX_PARKING, a.e[j].ac.at_name, NULL)];
            T_ASSERT(s->use != SBX_USE_MILITARY);
            T_ASSERT((a.e[j].ac.engine == 'H') == (s->use == SBX_USE_HELICOPTER));
            T_ASSERT(a.e[j].ac.callsign[0] != '\0' && a.e[j].ac.delay_s == 60 * (int)j);
        }
        sbx_air_free(&a);
    }
    T_CASE("every airline flies what it is given");
    {
        int kind, seed, lines = 0;
        size_t j;

        for (kind = AED_G_DEPARTURES; kind <= AED_G_ARRIVALS; kind++)
            for (seed = 0; seed < 40; seed++) {
                aed_gen_defaults(&e, (aed_gen_kind)kind, &g);
                g.seed = (uint32_t)seed;
                g.count = 8;
                g.all_there = 0;
                if (seed >= 20)
                    memcpy(g.airlines, "EZY RYR", 8);
                if (seed >= 30)
                    g.turboprops = 20; /* they have none: they fly what they have */
                if (aed_generate(&e, &g, &a, why, sizeof why) != 0)
                    continue;
                for (j = 0; j < a.n; j++) {
                    char al[4];
                    const char *cs = a.e[j].ac.callsign;
                    const sbx_type *ty = sbx_type_find(a.e[j].ac.type);
                    T_ASSERT(ty != NULL);
                    if (ty == NULL || strlen(cs) < 4 || cs[3] < '0' || cs[3] > '9' || cs[0] < 'A' || cs[1] < 'A' || cs[2] < 'A') {
                        T_ASSERT(ty != NULL && (type_private(ty) || strcmp(ty->icao, "C208") == 0)); /* a registration */
                        continue;
                    }
                    memcpy(al, cs, 3);
                    al[3] = '\0';
                    lines++;
                    if (sbx_type_share(al, ty) == 0)
                        printf("%s flies no %s\n", cs, a.e[j].ac.type);
                    T_ASSERT(sbx_type_share(al, ty) > 0);
                    T_ASSERT(seed < 20 || strcmp(al, "EZY") == 0 || strcmp(al, "RYR") == 0);
                }
                sbx_air_free(&a);
            }
        T_ASSERT(lines > 200);
    }
    T_CASE("the pattern on the right, all at once, landing");
    aed_gen_defaults(&e, AED_G_PATTERN, &g);
    g.right = g.land = 1;
    g.every_s = 0;
    T_EQ_INT(aed_generate(&e, &g, &a, why, sizeof why), 0);
    T_ASSERT(strncmp(a.e[0].ac.cmd[0], "erd ", 4) == 0 && strcmp(a.e[0].ac.cmd[1], "fs") == 0);
    T_ASSERT(a.e[2].ac.at_nm > a.e[1].ac.at_nm && a.e[2].ac.squawk == 1200);
    sbx_air_free(&a);
    sbx_apt_free(&t);
    aed_free(&e);
}

/* ---- anything, in any order ------------------------------------------------------------------ */

static unsigned seed;
static unsigned rnd(unsigned n)
{
    seed = seed * 1103515245u + 12345u;
    return n ? (seed >> 8) % n : 0;
}

/* What the screen has of its own: the empty row at the end, places on the map, the time line. */
static void on_screen(void)
{
    aed e;
    aed_spot sp;
    size_t n;
    some(&e, 3);
    T_CASE("the empty row at the end becomes an aircraft with what was typed in it");
    n = e.d.n;
    why[0] = '\0';
    T_EQ_INT(aed_add(&e, AED_C_CALLSIGN, "x", 0, why, sizeof why), -1);
    T_ASSERT(why[0] != '\0');
    T_EQ_INT(aed_add(&e, AED_C_CALLSIGN, "ryr77", 0, why, sizeof why), 0);
    T_EQ_INT((long long)e.d.n, (long long)n); /* only asked */
    aed_go(&e, 0, 0, 0);
    T_EQ_INT(aed_add(&e, AED_C_CALLSIGN, "ryr77", 1, why, sizeof why), 0);
    T_EQ_INT((long long)e.d.n, (long long)n + 1);
    T_EQ_INT((long long)e.cur, (long long)e.nview - 1);
    T_EQ_STR(get(&e, e.cur, AED_C_CALLSIGN), "RYR77");
    T_ASSERT(aed_aircraft(&e, e.cur)->at == SBX_AT_PARKING);
    there_and_back(&e, T(gui_scenario_undo_add));
    aed_sort(&e, AED_C_CALLSIGN, 1);
    T_EQ_INT(aed_add(&e, AED_C_TYPE, "B738", 1, why, sizeof why), 0);
    T_ASSERT(e.sort < 0 && e.cur == e.nview - 1u);
    T_EQ_STR(get(&e, e.cur, AED_C_CALLSIGN), "RYR78"); /* like the last one */
    T_EQ_STR(get(&e, e.cur, AED_C_TYPE), "B738");
    there_and_back(&e, T(gui_scenario_undo_add));
    T_CASE("a new one where the map was clicked");
    sp = aed_spot_at(&e, ft(-1200, -1000 + 250 * 6), TOL, 0);
    T_EQ_INT(sp.at, SBX_AT_PARKING);
    T_EQ_STR(sp.name, "107");
    T_EQ_INT(aed_new_at(&e, &sp, no_why, sizeof no_why), 0);
    T_EQ_STR(get(&e, e.cur, AED_C_PLACE), "107");
    sp = aed_spot_at(&e, ft(10, 4000 + 6076 * 5), TOL, 0);
    T_EQ_INT(sp.at, SBX_AT_FINAL);
    T_EQ_INT(aed_new_at(&e, &sp, no_why, sizeof no_why), 0);
    T_EQ_STR(get(&e, e.cur, AED_C_PLACE), "final 27 5 NM");
    T_EQ_STR(get(&e, e.cur, AED_C_ARR), "EITT");
    T_EQ_STR(get(&e, e.cur, AED_C_DEP), "");
    sp = aed_spot_at(&e, ft(10, 4000 + 6076 * 5), TOL, 1);
    T_EQ_INT(sp.at, SBX_AT_POSITION);
    T_EQ_INT(aed_new_at(&e, &sp, no_why, sizeof no_why), 0);
    T_EQ_INT(aed_aircraft(&e, e.cur)->at, SBX_AT_POSITION);
    there_and_back(&e, T(gui_scenario_undo_add));
    aed_free(&e);
    T_CASE("a stream on final");
    some(&e, 3);
    aed_mark_all(&e);
    T_EQ_INT(aed_place_final(&e, "27", 5, 4, why, sizeof why), 0);
    T_EQ_INT(aed_place_final(&e, "27", 6, 4, why, sizeof why), 0); /* typing */
    T_EQ_STR(get(&e, 0, AED_C_PLACE), "final 27 6 NM");
    T_EQ_STR(get(&e, 1, AED_C_PLACE), "final 27 10 NM");
    T_EQ_STR(get(&e, 2, AED_C_PLACE), "final 27 14 NM");
    T_EQ_INT(aed_place_final(&e, "27", 90, 40, why, sizeof why), -1);
    there_and_back(&e, T(gui_scenario_undo_place));
    T_CASE("the time line: all that are chosen move together, and come back whole");
    aed_mark_all(&e);
    T_EQ_INT(aed_spread(&e, 60, 90), 3);
    T_EQ_INT(aed_spread(&e, 60, 120), 3);
    T_EQ_STR(get(&e, 2, AED_C_AFTER), "5:00");
    there_and_back(&e, T(gui_scenario_undo_times));
    aed_mark_all(&e);
    T_EQ_INT(aed_shift_time(&e, 1, 0), 0);
    T_EQ_STR(get(&e, 0, AED_C_AFTER), ""); /* it cannot come before the start */
    T_EQ_STR(get(&e, 2, AED_C_AFTER), "2:00");
    T_EQ_INT(aed_shift_time(&e, 1, 240), 0);
    T_EQ_STR(get(&e, 0, AED_C_AFTER), "2:00"); /* and has kept its distance */
    T_EQ_STR(get(&e, 1, AED_C_AFTER), "4:00");
    T_EQ_STR(get(&e, 2, AED_C_AFTER), "6:00");
    there_and_back(&e, T(gui_scenario_undo_times));
    aed_mark_none(&e);
    aed_go(&e, 1, 0, 0);
    T_EQ_INT(aed_shift_time(&e, 1, 30), 0);
    T_EQ_STR(get(&e, 0, AED_C_AFTER), "2:00");
    T_EQ_STR(get(&e, 1, AED_C_AFTER), "0:30");
    T_CASE("another airport in the file is a change of the file");
    {
        sbx_apt a;
        airport(&a);
        aed_seal(&e);
        aed_mark_saved(&e);
        T_EQ_INT(aed_set_airport(&e, &a), 0);
        T_ASSERT(!aed_dirty(&e)); /* it is not in it */
        T_EQ_INT(aed_set_embed(&e, 1), 0);
        aed_mark_saved(&e);
        T_ASSERT(!aed_dirty(&e) && aed_changes(&e) == 0);
        T_EQ_INT(aed_set_airport(&e, &a), 0);
        T_ASSERT(aed_dirty(&e) && aed_changes(&e) == -1);
        aed_mark_saved(&e);
        T_ASSERT(!aed_dirty(&e));
        sbx_apt_free(&a);
    }
    T_CASE("which cell a problem is about");
    T_EQ_INT(aed_issue_col(SBX_I_CALLSIGN_TWICE), AED_C_CALLSIGN);
    T_EQ_INT(aed_issue_col(SBX_I_COMMAND), AED_C_DO);
    T_EQ_INT(aed_issue_col(SBX_I_SAME_SPOT), AED_C_PLACE);
    aed_free(&e);
}

static void any_step(aed *e, buf *clip)
{
    static const char *const vals[] = {"EIN7",  "A320", "101", "final 27 9", "IFR", "EGLL", "FL330", "2201", "3:00", "",
                                       "taxi a 27; hold", "radial 90 7", "53.4 -6.3", "V", "J", "x:y", "!", "108", "BAW1", "standby"};
    size_t row = rnd((unsigned)e->nview + 1u);
    aed_col c = (aed_col)rnd(AED_COLS);
    const char *v = vals[rnd(20)];
    sbx_air a;
    aed_gen g;
    switch (rnd(38)) {
    case 0: case 1: case 2: case 3: case 4: (void)aed_set(e, row, c, v, why, sizeof why); break;
    case 5: (void)aed_set_marked(e, c, v, why, sizeof why); break;
    case 6: (void)aed_clear(e, c); break;
    case 7: (void)aed_fill_down(e, c, why, sizeof why); break;
    case 8: case 9: if (e->d.n < 60) (void)aed_new(e, no_why, sizeof no_why); break;
    case 10: if (e->d.n < 60) (void)aed_new_heading(e, v, no_why, sizeof no_why); break;
    case 11: if (e->d.n < 60) (void)aed_duplicate(e, no_why, sizeof no_why); break;
    case 12: if (e->nmark < 6) (void)aed_delete(e); break;
    case 13: case 14: (void)aed_move(e, (int)rnd(2)); break;
    case 15: (void)aed_move_to(e, row, rnd((unsigned)e->nview + 1u)); break;
    case 16: aed_sort(e, (int)rnd(AED_COLS + 1) - 1, (int)rnd(2)); break;
    case 17: (void)aed_sort_apply(e); break;
    case 18: buf_reset(clip); (void)aed_copy(e, clip); break;
    case 19: if (e->d.n < 60) (void)aed_paste(e, buf_slice(clip), why, sizeof why); break;
    case 20: case 21: aed_go(e, row, (int)c, (int)rnd(2)); break;
    case 22: aed_mark(e, row, (int)rnd(2)); break;
    case 23: aed_mark_all(e); break;
    case 24: aed_mark_none(e); break;
    case 25: (void)aed_place_stand(e, v, why, sizeof why); break;
    case 26: (void)aed_place_final(e, rnd(2) ? "27" : "09", (double)rnd(20), (double)rnd(5), why, sizeof why); break;
    case 27: (void)aed_place_radial(e, (double)rnd(360), (double)rnd(20), 3000.0, why, sizeof why); break;
    case 28: (void)aed_place_at(e, ft((double)rnd(9000), (double)rnd(9000))); break;
    case 29: (void)aed_set_alt(e, rnd(9) ? (double)rnd(9000) - 100.0 : AED_AUTO); (void)aed_set_speed(e, rnd(9) ? (double)rnd(300) : AED_AUTO);
             (void)aed_set_heading(e, (double)rnd(360)); break;
    case 30: {
        const sbx_acdef *d = aed_aircraft(e, row);
        aed_update(e);
        if (d == NULL)
            break;
        (void)aed_press(e, d->pos, TOL, rnd(4) == 0);
        (void)aed_drag(e, ft((double)rnd(5000) - 2500.0, (double)rnd(5000) - 2500.0), TOL, (int)rnd(2));
        (void)aed_drag(e, ft((double)rnd(5000) - 2500.0, (double)rnd(5000) - 2500.0), TOL, (int)rnd(2));
        if (rnd(4) == 0)
            (void)aed_cancel(e);
        else
            aed_release(e);
        break;
    }
    case 31: aed_check(e); (void)aed_fix_all(e); break;
    case 33: if (e->d.n < 60) (void)aed_add(e, c, v, (int)rnd(4), why, sizeof why); break;
    case 34: {
        aed_spot s = aed_spot_at(e, ft((double)rnd(5000) - 2500.0, (double)rnd(5000) - 2500.0), TOL, (int)rnd(2));
        if (e->d.n < 60)
            (void)aed_new_at(e, &s, no_why, sizeof no_why);
        break;
    }
    case 35: (void)aed_shift_time(e, row, (int)rnd(900) - 60); if (rnd(2)) aed_seal(e); break;
    case 36: (void)aed_spread(e, (int)rnd(300), (int)rnd(300)); break;
    case 32: (void)aed_set_command(e, row, rnd(3), v, why, sizeof why); break;
    default:
        aed_gen_defaults(e, (aed_gen_kind)rnd(3), &g);
        g.count = 3;
        g.seed = rnd(999);
        if (e->d.n < 60 && aed_generate(e, &g, &a, why, sizeof why) == 0) {
            (void)aed_take(e, &a, rnd(2) ? "More" : "");
            sbx_air_free(&a);
        }
        break;
    }
}

static int sound(const aed *e)
{
    size_t i, k, n = 0, shown = 0;
    for (i = 0; i < e->d.n; i++) {
        n += e->mark[i] != 0;
        shown += e->sort < 0 || e->d.e[i].is_ac;
        if (e->id[i] == 0 || e->id[i] >= e->next_id)
            return 0;
        for (k = 0; k < i; k++) {
            if (e->id[i] == e->id[k])
                return 0;
            if (e->d.e[i].is_ac && e->d.e[k].is_ac && strcmp(e->d.e[i].ac.callsign, e->d.e[k].ac.callsign) == 0)
                return 0;
        }
    }
    if (n != e->nmark || shown != e->nview || (e->nview > 0 && e->cur >= e->nview) || (e->nview == 0 && e->cur != 0))
        return 0;
    for (i = 0; i < e->nview; i++)
        for (k = 0; k < i; k++)
            if (e->view[i] == e->view[k] || e->view[i] >= e->d.n)
                return 0;
    return 1;
}

#define TRAIL 100u

static void random_steps(void)
{
    unsigned round;
    size_t steps = 0;
    T_CASE("anything in any order, undone and done again");
    for (round = 0; round < 60; round++) {
        aed e;
        sbx_air trail[TRAIL];
        unsigned long revs[TRAIL];
        size_t n = 0, i;
        int bad = 0;
        buf clip;
        buf_init(&clip, 1u << 20);
        seed = round + 1u;
        some(&e, 6);
        aed_update(&e);
        T_EQ_INT(aed_document(&e, &trail[n]), 0);
        revs[n++] = e.rev;
        for (i = 0; i < 260 && n + 3u < TRAIL && !bad; i++) {
            size_t past = e.npast;
            any_step(&e, &clip);
            aed_seal(&e);
            aed_update(&e);
            if (!sound(&e))
                bad = 1;
            else if (e.npast == past && !same_docs(&e, &trail[n - 1u]))
                bad = 2;
            else if (e.npast > past) { /* one step, or three: the numbers */
                size_t m = e.npast - past, k;
                for (k = 1; k < m; k++)
                    (void)aed_undo(&e);
                for (k = 0; k < m && !bad; k++) {
                    aed_update(&e);
                    if (aed_document(&e, &trail[n]) != 0)
                        bad = 3;
                    else
                        revs[n++] = e.rev;
                    if (k + 1u < m)
                        (void)aed_redo(&e);
                }
            }
            if (!bad && rnd(10) == 0) {
                unsigned k, back = rnd(6) + 1u, did = 0;
                for (k = 0; k < back && e.npast > e.npast - n + 1u && did + 1u < n; k++)
                    did += aed_undo(&e) == 0;
                aed_update(&e);
                if (!sound(&e) || !same_docs(&e, &trail[n - 1u - did]))
                    bad = 4;
                for (k = 0; k < did; k++)
                    (void)aed_redo(&e);
                aed_update(&e);
                if (!sound(&e) || !same_docs(&e, &trail[n - 1u]))
                    bad = 5;
            }
        }
        for (i = n - 1u; i > 0 && !bad; i--) {
            bad = aed_undo(&e) != 0 ? 6 : 0;
            aed_update(&e);
            if (!same_docs(&e, &trail[i - 1u]) || e.rev != revs[i - 1u] || !sound(&e))
                bad = 7;
        }
        for (i = 1; i < n && !bad; i++) {
            bad = aed_redo(&e) != 0 ? 8 : 0;
            aed_update(&e);
            if (!same_docs(&e, &trail[i]) || e.rev != revs[i] || !sound(&e))
                bad = 9;
        }
        t_checks++;
        if (bad)
            t_fail(__FILE__, __LINE__, "round %u, %u steps: %d (%s)", round, (unsigned)n, bad, e.last);
        steps += n;
        for (i = 0; i < n; i++)
            sbx_air_free(&trail[i]);
        buf_free(&clip);
        aed_free(&e);
    }
    T_ASSERT(steps > 3000);
}

/* ---- as many rows as there can be ----------------------------------------------------------- */

static double cpu_s(clock_t from) { return (double)(clock() - from) / CLOCKS_PER_SEC; }

/* n rows EIN1.. as another program has them. */
static void rows_text(buf *b, unsigned n)
{
    unsigned i;
    for (i = 1; i <= n; i++) {
        char z[160];
        snprintf(z, sizeof z, "EIN%u:A320:J:I:EITT:EGLL:24000:DCT:/v/:2000:N:53.%05u:-6.26762:200:0:357\r\n", i, 40000u + i);
        buf_puts(b, z);
    }
}

static int twice(const aed *e)
{
    static unsigned char seen[10000];
    size_t i, n = 0;
    memset(seen, 0, sizeof seen);
    for (i = 0; i < e->d.n; i++) {
        int v = 0;
        if (strncmp(e->d.e[i].ac.callsign, "EIN", 3) != 0 || slice_to_int(slice_cstr(e->d.e[i].ac.callsign + 3), 1, 9999, &v) != 0)
            return -1;
        n += seen[v]++ != 0;
    }
    return (int)n;
}

static void many(void)
{
    aed e;
    buf b;
    clock_t t;
    sbx_air was;
    double most = 0.0, took;
    unsigned long rev;
    begin(&e);
    T_CASE("4000 rows: each thing well under a second, and no callsign twice");
#define TIMED(what)                                                                                                  \
    do {                                                                                                             \
        t = clock();                                                                                                 \
        what;                                                                                                        \
        took = cpu_s(t);                                                                                              \
        most = took > most ? took : most;                                                                            \
        t_checks++;                                                                                                  \
        if (took > 2.0) /* also with the sanitizers and other work on the machine */                                    \
            t_fail(__FILE__, __LINE__, "%.2f s: %s", took, #what);                                                   \
    } while (0)
    buf_init(&b, 1u << 20);
    rows_text(&b, 2000);
    TIMED(T_EQ_INT(aed_paste(&e, buf_slice(&b), why, sizeof why), 2000));
    TIMED(T_EQ_INT(aed_paste(&e, buf_slice(&b), why, sizeof why), 2000));
    T_EQ_INT((long long)e.d.n, 4000);
    T_EQ_INT(twice(&e), 0);
    T_EQ_STR(e.d.e[0].ac.callsign, "EIN1");
    T_EQ_STR(e.d.e[2000].ac.callsign, "EIN2001"); /* the next free ones, in their order */
    T_EQ_STR(e.d.e[3999].ac.callsign, "EIN4000");
    T_CASE("no room: said before anything is done");
    T_EQ_INT(aed_document(&e, &was), 0);
    rev = e.rev;
    TIMED(T_EQ_INT(aed_paste(&e, buf_slice(&b), why, sizeof why), -1));
    T_EQ_STR(why, said(T(gui_scenario_why_full), 4000));
    T_EQ_INT(aed_duplicate(&e, why, sizeof why), -1);
    T_EQ_STR(why, said(T(gui_scenario_why_full), 4000));
    T_EQ_INT(aed_new(&e, why, sizeof why), -1);
    T_EQ_INT(aed_new_heading(&e, "x", why, sizeof why), -1);
    T_EQ_INT(aed_add(&e, AED_C_CALLSIGN, "EIN9", 1, why, sizeof why), -1);
    T_ASSERT(e.rev == rev && same_docs(&e, &was));
    sbx_air_free(&was);
    T_CASE("all of them changed at once");
    aed_mark_all(&e);
    TIMED(T_EQ_INT(aed_fill_down(&e, AED_C_CALLSIGN, why, sizeof why), 3999));
    T_EQ_INT(twice(&e), 0);
    T_EQ_STR(e.d.e[3999].ac.callsign, "EIN4000");
    SET(&e, 0, AED_C_DO, "taxi A 27; hold short 27");
    aed_mark_all(&e);
    TIMED(T_EQ_INT(aed_fill_down(&e, AED_C_DO, why, sizeof why), 3999));
    T_EQ_STR(get(&e, 3999, AED_C_DO), "taxi A 27; hold short 27");
    TIMED(aed_update(&e));
    TIMED(aed_sort(&e, AED_C_CALLSIGN, 1));
    TIMED(T_EQ_INT(aed_undo(&e), 0));
    TIMED(T_EQ_INT(aed_redo(&e), 0));
    aed_sort(&e, -1, 0);
    TIMED(T_EQ_INT(aed_delete(&e), 0));
    T_EQ_INT((long long)e.d.n, 0);
    TIMED(T_EQ_INT(aed_undo(&e), 0));
    T_CASE("half of them duplicated");
    aed_mark_none(&e);
    aed_go(&e, 0, 0, 0);
    aed_go(&e, 1999, 0, 1);
    TIMED(T_EQ_INT(aed_delete(&e), 0));
    aed_mark_all(&e);
    TIMED(T_EQ_INT(aed_duplicate(&e, why, sizeof why), 0));
    T_EQ_INT((long long)e.d.n, 4000);
    T_EQ_INT(twice(&e), 0);
    T_ASSERT(e.d.n == 4000 && e.nmark == 2000);
    T_CASE("one more than there is room for");
    aed_mark_none(&e);
    aed_go(&e, 0, 0, 0);
    T_EQ_INT(aed_delete(&e), 0);
    aed_go(&e, 0, 0, 0);
    aed_go(&e, 1, 0, 1);
    T_EQ_INT(aed_duplicate(&e, why, sizeof why), -1);
    T_EQ_STR(why, said(TN(gui_scenario_why_room, 1), 4000, 1));
    printf("    the slowest: %.2f s\n", most);
    buf_free(&b);
    aed_free(&e);
#undef TIMED

    T_CASE("callsigns that end in letters, or have no room for a number");
    begin(&e);
    buf_init(&b, 4096);
    {
        static const char *const L[] = {"N123AB", "N123AB", "N123AB", "N9Z", "N9Z", "GABCDEFGHI", "GABCDEFGHI", "GABCDEFGHI", "EIN099", "EIN099", "EIN99", "EIN99", "N123AB"},
                                *const R[] = {"N123AB", "N124AB", "N125AB", "N9Z", "N10Z", "GABCDEFGHI", "GABCDEFGH2", "GABCDEFGH3", "EIN099", "EIN100", "EIN99", "EIN101", "N126AB"};
        size_t i;
        for (i = 0; i < sizeof L / sizeof L[0]; i++) {
            buf_puts(&b, L[i]);
            buf_puts(&b, ":A320:J:I:EITT:EGLL:24000:DCT:/v/:2000:N:53.4:-6.26762:200:0:357\r\n");
        }
        T_EQ_INT(aed_paste(&e, buf_slice(&b), why, sizeof why), (long long)(sizeof L / sizeof L[0]));
        for (i = 0; i < sizeof R / sizeof R[0] && i < e.d.n; i++)
            T_EQ_STR(e.d.e[i].ac.callsign, R[i]);
    }
    buf_free(&b);
    aed_free(&e);
}

/* Rows whose places are only names, as the airport is not there: they can be copied all the same. */
static void copied(void)
{
    static const char TWO[] = "{\"format\":\"openfsd scenario\",\"version\":1,\"aircraft\":[{\"callsign\":\"EIN1\",\"type\":\"A320\",\"at\":{\"stand\":\"101\"}},"
                              "{\"callsign\":\"EIN2\",\"type\":\"A320\",\"at\":{\"final\":\"27\",\"distance\":8}}]}";
    aed e, f;
    sbx_air d;
    buf b;
    T_CASE("copied without the airport");
    T_EQ_INT(sbx_scenario_read(slice_cstr(TWO), &d, NULL, NULL), 0);
    aed_init(&e);
    aed_reset(&e, &d, 1);
    aed_mark_all(&e);
    buf_init(&b, 1u << 16);
    T_EQ_INT(aed_copy(&e, &b), 0);
    T_ASSERT(b.len > 0);
    aed_init(&f);
    T_EQ_INT(aed_paste(&f, buf_slice(&b), why, sizeof why), 2);
    T_EQ_STR(get(&f, 0, AED_C_PLACE), "101");
    T_EQ_STR(get(&f, 1, AED_C_PLACE), "final 27 8 NM");
    buf_reset(&b);
    T_CASE("nothing at all is copied without a mistake, too");
    aed_free(&e);
    aed_init(&e);
    aed_mark_all(&e);
    (void)aed_copy(&e, &b);
    buf_free(&b);
    aed_free(&e);
    aed_free(&f);
}

/* ---- numbers as people write them ------------------------------------------------------------ */

static void figures(void)
{
    static const struct {
        const char *text, *is; /* NULL: refused */
    } T[] = {{"53.4 -6.2 0 ft 0 kt 360", "53.40000 -6.20000 0 ft 0 kt 360\xc2\xb0"},
             {"53.4 -6.2 0 ft 360", NULL},
             {"53.42 -6.27", "53.42000 -6.27000 360\xc2\xb0"},
             {"53.42, -6.27", "53.42000 -6.27000 360\xc2\xb0"},
             {"53.42,-6.27 3000 ft 180 kt 90\xc2\xb0", "53.42000 -6.27000 3000 ft 180 kt 90\xc2\xb0"},
             {"N53.42 W6.27 3,000 ft", "53.42000 -6.27000 3000 ft 90\xc2\xb0"},
             {"53,42 -6,27", NULL},
             {"53,42", NULL},
             {"53,42, -6,27", NULL},
             {"53.42 -6.27 300", NULL},
             {"53.42 -6.27 300 200", NULL},
             {"53.42 -6.27 3.000 ft", NULL},
             {"53.42 -6.27 -100 ft", NULL},
             {"53.42 -6.27 -20 kt", NULL},
             {"final 27 8 3000", "final 27 8 NM 3000 ft"},
             {"final 27 8,5", NULL},
             {"final 27 8.5 3,500", "final 27 8.5 NM 3500 ft"},
             {"final 27 8 3.000", NULL},
             {"final 27 8 -100 ft", NULL},
             {"final 27 8 61000 ft", NULL},
             {"radial 200 6 1.500", NULL},
             {"radial 200 6 1500", "radial 200 6 NM 1500 ft"}},
      H[] = {{"3000", "3000"}, {"3,000", "3000"}, {" 3000 ft ", "3000"}, {"FL90", "9000"}, {"fl 90", "9000"}, {"250", "250"}, {"0", "0"}, {"1250.5", "1250.5"},
             {"3.000", NULL}, {"-100", NULL}, {"30,00", NULL}, {"3 000", NULL}, {"70000", NULL}, {"FL700", NULL}, {"", NULL}, {"x", NULL}, {"200 kt", NULL}, {"FL9.000", NULL}};
    aed e;
    size_t i;
    double v;
    begin(&e);
    T_EQ_INT(aed_new(&e, why, sizeof why), 0);
    T_CASE("a place is what was meant, or it is refused");
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        char was[AED_CELL];
        snprintf(was, sizeof was, "%s", get(&e, 0, AED_C_PLACE));
        if (T[i].is != NULL) {
            SET(&e, 0, AED_C_PLACE, T[i].text);
            T_EQ_STR(get(&e, 0, AED_C_PLACE), T[i].is);
        } else {
            why[0] = '\0';
            T_EQ_INT(aed_set(&e, 0, AED_C_PLACE, T[i].text, why, sizeof why), -1);
            T_ASSERT(why[0] != '\0');
            T_EQ_STR(get(&e, 0, AED_C_PLACE), was);
        }
    }
    T_EQ_INT(aed_set(&e, 0, AED_C_PLACE, "53,42 -6,27", why, sizeof why), -1);
    T_ASSERT(strstr(why, "53.42 -6.27") != NULL);
    T_CASE("so is a height");
    for (i = 0; i < sizeof H / sizeof H[0]; i++) {
        char z[32];
        T_EQ_INT(aed_parse_alt(&e, H[i].text, &v, why, sizeof why), H[i].is != NULL ? 0 : -1);
        if (H[i].is != NULL) {
            snprintf(z, sizeof z, "%g", v);
            T_EQ_STR(z, H[i].is);
        }
    }
    T_EQ_INT(aed_parse_alt(&e, "3.000", &v, why, sizeof why), -1);
    T_EQ_STR(why, said(T(gui_scenario_why_point), "3", "3000"));
    T_CASE("below the sea there are airports, too");
    e.apt->field_ft = -11.0;
    T_EQ_INT(aed_parse_alt(&e, "-11", &v, why, sizeof why), 0);
    T_EQ_INT(aed_parse_alt(&e, "-100", &v, why, sizeof why), -1);
    aed_free(&e);
}

void suite_gui_airedit(void)
{
    many();
    copied();
    figures();
    cells();
    rows();
    places();
    problems();
    dozens();
    files();
    left_open();
    typed_texts();
    rest();
    on_screen();
    random_steps();
}
