/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox's window in native clients, without a window
 * (adapters/native/sweatbox_view.h). */
#include <stdio.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "../../adapters/native/sweatbox_view.h"
#include "text/adapters.h"

/* A text of locale/ with its values. */
static char filled[600];
#define FILLED(...) ((void)text_snprintf(filled, sizeof filled, __VA_ARGS__), filled)

static void name(char *dst, size_t cap, const char *s)
{
    size_t n = strlen(s);
    T_ASSERT(n < cap);
    memcpy(dst, s, n + 1u);
}

/* ---- where things are --------------------------------------------------------------- */

static int apart(const osw_box *a, const osw_box *b)
{
    return a->x + a->w <= b->x || b->x + b->w <= a->x || a->y + a->h <= b->y || b->y + b->h <= a->y;
}

static void one_layout(osw_size *s)
{
    osw_box b[OSW_PARTS];
    int i, k;
    osw_layout(s, b);
    for (i = 0; i < OSW_PARTS; i++) {
        if (!b[i].shown)
            continue;
        if (b[i].w < 16 * s->dpi / 96 || b[i].h < s->text_h || b[i].x < 0 || b[i].y < 0 || b[i].x + b[i].w > s->w ||
            b[i].y + b[i].h > s->h)
            t_fail(__FILE__, __LINE__, "part %d at %d,%d %dx%d in %dx%d, dpi %d", i, b[i].x, b[i].y, b[i].w, b[i].h, s->w,
                   s->h, s->dpi);
        for (k = 0; k < i; k++)
            if (b[k].shown && !apart(&b[i], &b[k]))
                t_fail(__FILE__, __LINE__, "parts %d and %d overlap in %dx%d, dpi %d", k, i, s->w, s->h, s->dpi);
    }
    T_ASSERT(b[OSW_LIST].h >= 4 * s->text_h && b[OSW_LOG].h >= 2 * s->text_h);
    T_ASSERT(b[OSW_FILE_TEXT].shown == (s->file != 0) && b[OSW_FILE_BAR].shown == (s->file == 1) && b[OSW_FILE_CANCEL].shown == (s->file == 1));
    T_ASSERT(b[OSW_ACTION].shown == (s->nactions > 0));
}

static void test_layout(void)
{
    static const int dpis[] = {96, 120, 144, 168, 192, 288}, texts[] = {15, 20, 24, 27, 32, 45};
    osw_size s;
    osw_box b[OSW_PARTS], c[OSW_PARTS];
    int i, k, w, h, extra;
    T_CASE("sweatbox window: everything has its place at every size");
    for (i = 0; i < 6; i++) {
        memset(&s, 0, sizeof s);
        s.dpi = dpis[i];
        s.text_h = texts[i];
        osw_smallest(s.dpi, s.text_h, &w, &h);
        if (i == 0)
            T_ASSERT(w <= 760 && h <= 560); /* fits a small screen */
        for (extra = 0; extra < 1500; extra += 130)
            for (s.nactions = 0; s.nactions <= OSW_ACTIONS; s.nactions += 4) {
                for (k = 0; k < s.nactions; k++)
                    s.action_w[k] = (40 + 9 * k) * s.dpi / 96;
                s.file = (extra / 130) % 3;
                s.w = w + extra;
                s.h = h + extra / 2;
                one_layout(&s);
            }
    }
    T_CASE("sweatbox window: what comes and goes moves nothing else");
    s.dpi = 96;
    s.text_h = 15;
    s.w = 800;
    s.h = 600;
    s.nactions = 0;
    s.file = 0;
    osw_layout(&s, b);
    s.nactions = OSW_ACTIONS;
    s.file = 1;
    osw_layout(&s, c);
    for (i = 0; i < OSW_PARTS; i++)
        if (b[i].shown && i != OSW_CLOCK)
            T_ASSERT(memcmp(&b[i], &c[i], sizeof b[i]) == 0);
    T_CASE("sweatbox window: the same in the .NET clients"); /* SweatboxViewTests.cs has these numbers */
    {
        static const int part[] = {OSW_SWITCH,   OSW_SESSION, OSW_CLOSE,  OSW_SKIP,       OSW_SCENARIO_MORE, OSW_FILE_BAR,
                                   OSW_LIST,     OSW_CHOSEN,  OSW_ACTION + 1, OSW_ACTION + 2, OSW_LOG,       OSW_LINE};
        char t[400];
        size_t n = 0;
        s.nactions = 3;
        s.action_w[0] = 60;
        s.action_w[1] = 700;
        s.action_w[2] = 30;
        osw_layout(&s, b);
        for (i = 0; i < 12; i++)
            n += (size_t)snprintf(t + n, sizeof t - n, " %d,%d,%d,%d", b[part[i]].x, b[part[i]].y, b[part[i]].w, b[part[i]].h);
        T_EQ_STR(t, " 712,8,80,25 64,39,309,25 268,70,62,25 200,101,62,25 766,70,26,25 609,137,115,15 "
                    "8,163,784,172 8,341,784,15 8,390,718,25 732,390,48,25 8,421,784,119 98,546,626,25");
        osw_smallest(96, 15, &w, &h);
        T_ASSERT(w == 724 && h == 482);
    }
}

/* ---- what can be done ---------------------------------------------------------------- */

static void test_state(void)
{
    oa_sbx_status st;
    oa_sbx_session s;
    osw_state o;
    char t[100], count[100];
    T_CASE("sweatbox window: what it says and what can be pressed");
    memset(&st, 0, sizeof st);
    memset(&s, 0, sizeof s);
    osw_state_of(&st, NULL, 0, &o);
    T_EQ_STR(o.status, T(adapters_sweatbox_state_not_connected));
    T_ASSERT(!o.can[OSW_SWITCH] && !o.can[OSW_LINE] && !o.can[OSW_AIRPORT_UPLOAD] && o.can[OSW_ON_TOP] && o.button[0] == '\0');
    st.state = OA_SBX_OFF;
    osw_state_of(&st, NULL, 0, &o);
    T_EQ_STR(o.status, T(adapters_sweatbox_state_off));
    T_ASSERT(!o.can[OSW_SWITCH]);
    st.may_admin = 1;
    osw_state_of(&st, NULL, 0, &o);
    T_EQ_STR(o.status, T(adapters_sweatbox_state_off_admin));
    T_EQ_STR(o.button, T(adapters_sweatbox_state_turn_on));
    T_ASSERT(o.can[OSW_SWITCH] && !o.can[OSW_NEW]);
    st.state = OA_SBX_FORBIDDEN;
    st.enabled = 1;
    st.min_rating = 8;
    osw_state_of(&st, NULL, 0, &o);
    T_EQ_STR(o.status, FILLED(T(adapters_sweatbox_state_needs_rating), "I1"));
    T_EQ_STR(o.button, T(adapters_sweatbox_state_turn_off));
    st.forced = 1;
    osw_state_of(&st, NULL, 0, &o);
    T_ASSERT(!o.can[OSW_SWITCH] && o.button[0] == '\0');
    st.min_rating = 0;
    osw_state_of(&st, NULL, 0, &o);
    T_EQ_STR(o.status, T(adapters_sweatbox_state_not_allowed));
    st.state = OA_SBX_READY;
    osw_state_of(&st, NULL, 0, &o);
    T_EQ_STR(o.status, T(adapters_sweatbox_state_on));
    T_EQ_STR(o.clock, T(adapters_sweatbox_load_or_join));
    st.min_rating = 8;
    st.max_sessions = 2;
    st.sessions = 2;
    osw_state_of(&st, NULL, 2, &o);
    T_EQ_STR(o.status, FILLED(T(adapters_sweatbox_state_on_from_rating), "I1"));
    T_ASSERT(o.can[OSW_JOIN] && !o.can[OSW_NEW] && !o.can[OSW_LEAVE] && !o.can[OSW_PAUSE] && o.can[OSW_LINE]);
    T_ASSERT(!o.can[OSW_AIRPORT_LOAD] && !o.can[OSW_SCENARIO_LOAD]); /* they would open a third one */
    st.sessions = 1;
    osw_state_of(&st, NULL, 2, &o);
    T_ASSERT(o.can[OSW_NEW] && o.can[OSW_AIRPORT_LOAD] && o.can[OSW_SCENARIO_LOAD]);
    st.sessions = 2;
    s.id = 2;
    s.paused = 1;
    s.elapsed_s = 3723;
    s.aircraft = 5;
    s.waiting = 2;
    s.next_s = 65;
    s.freq_khz = 199997;
    osw_state_of(&st, &s, 2, &o);
    {
        char paused[100], next[100];
        (void)text_snprintf(paused, sizeof paused, T(adapters_sweatbox_paused), "1:02:03");
        (void)text_snprintf(count, sizeof count, TN(adapters_sweatbox_aircraft, 5), 5u);
        (void)text_snprintf(next, sizeof next, TN(adapters_sweatbox_to_come, 2), 2u, "1:05");
        T_EQ_STR(o.clock, FILLED("%s  \xc2\xb7  199.997  \xc2\xb7  %s, %s", paused, count, next));
    }
    T_ASSERT(!o.can[OSW_JOIN] && o.can[OSW_LEAVE] && o.joined && o.paused && !o.steer);
    T_ASSERT(!o.can[OSW_PAUSE] && !o.can[OSW_CLOSE] && !o.can[OSW_ACTION] && !o.can[OSW_AIRPORT_LOAD] &&
             !o.can[OSW_SCENARIO_LOAD]);
    s.mine = 1;
    osw_state_of(&st, &s, 1, &o);
    T_ASSERT(o.can[OSW_JOIN] && o.can[OSW_PAUSE] && o.can[OSW_CLOSE] && o.can[OSW_ACTION_LAST] && o.can[OSW_AIRPORT_LOAD]);
    T_ASSERT(!o.can[OSW_BACK] && o.can[OSW_SCENARIO_LOAD]); /* a scenario brings its airport */
    name(s.icao, sizeof s.icao, "EIDW");
    s.rewind_s = 5;
    osw_state_of(&st, &s, 1, &o);
    T_ASSERT(o.can[OSW_BACK] && o.can[OSW_SCENARIO_LOAD]);

    T_CASE("sweatbox window: a session in the list");
    osw_session_text(&s, t, sizeof t);
    (void)text_snprintf(count, sizeof count, TN(adapters_sweatbox_aircraft, 5), 5u);
    T_EQ_STR(t, FILLED("2  %s, EIDW, %s", T(adapters_sweatbox_no_name), count));
    name(s.name, sizeof s.name, "Evening class");
    name(s.owner, sizeof s.owner, "EIDW_I");
    osw_session_text(&s, t, sizeof t);
    T_EQ_STR(t, FILLED("2  Evening class, EIDW, EIDW_I, %s", count));
    osw_clock(59, t, sizeof t);
    T_EQ_STR(t, "0:59");
}

/* ---- the list of aircraft --------------------------------------------------------------- */

static oa_sbx_aircraft ac[300];

static void plane(size_t i, uint64_t id, const char *cs, int st, int alt)
{
    memset(&ac[i], 0, sizeof ac[i]);
    ac[i].session = id;
    ac[i].st = st;
    ac[i].alt_ft = alt;
    ac[i].on_ground = alt == 0;
    name(ac[i].callsign, sizeof ac[i].callsign, cs);
    name(ac[i].status, sizeof ac[i].status, "Taxiing");
}

static size_t changes(const osw_table *t)
{
    size_t i, n = 0;
    for (i = 0; i < t->n; i++)
        n += t->changed[i];
    return n;
}

static void test_table(void)
{
    osw_table t;
    size_t i;
    memset(&t, 0, sizeof t);
    T_CASE("sweatbox window: the aircraft");
    T_EQ_INT(osw_table_set(&t, ac, 0), 0);
    T_ASSERT(t.n == 0 && osw_table_at(&t, 0) == NULL && osw_table_type(&t, 0, "A") == 0);
    plane(0, 11, "BAW2", OA_SBX_ST_FINAL, 1200);
    plane(1, 12, "ein1", OA_SBX_ST_TAXI, 0);
    plane(2, 13, "RYR3", OA_SBX_ST_PARKED, 0);
    ac[0].vs_fpm = -700;
    ac[0].gs_kt = 140;
    name(ac[0].dep, sizeof ac[0].dep, "EGLL");
    name(ac[0].arr, sizeof ac[0].arr, "EIDW");
    T_EQ_INT(osw_table_set(&t, ac, 3), 0);
    T_EQ_INT(changes(&t), 3);
    T_EQ_STR(t.row[0].cell[OSW_C_CALLSIGN], "BAW2");
    T_EQ_STR(t.row[0].cell[OSW_C_ALT], "1200 \xe2\x86\x93");
    T_EQ_STR(t.row[0].cell[OSW_C_SPEED], "140");
    T_EQ_STR(t.row[0].cell[OSW_C_PLAN], "EGLL \xe2\x80\x93 EIDW");
    T_ASSERT(t.row[1].cell[OSW_C_ALT][0] == '\0' && t.row[1].cell[OSW_C_SPEED][0] == '\0' && t.row[1].cell[OSW_C_PLAN][0] == '\0');

    T_CASE("sweatbox window: only what changed is drawn again");
    T_EQ_INT(osw_table_set(&t, ac, 3), 0);
    T_EQ_INT(changes(&t), 0);
    ac[2].lat = 1.0; /* not shown */
    ac[1].gs_kt = 12;
    T_EQ_INT(osw_table_set(&t, ac, 3), 0);
    T_ASSERT(changes(&t) == 1 && t.changed[1]);

    T_CASE("sweatbox window: sorted, both ways");
    t.chosen = 12;
    T_EQ_INT(osw_table_sort(&t, OSW_C_STATUS), 0);
    T_ASSERT(t.row[0].id == 13 && t.row[1].id == 12 && t.row[2].id == 11 && changes(&t) == 2);
    T_EQ_INT(osw_table_sort(&t, OSW_C_STATUS), 0);
    T_ASSERT(t.down && t.row[0].id == 11 && osw_table_find(&t, t.chosen) == 1);
    T_EQ_INT(osw_table_sort(&t, OSW_C_ALT), 0);
    T_ASSERT(!t.down && t.row[2].id == 11);
    T_EQ_INT(osw_table_sort(&t, OSW_COLS), -1);
    T_EQ_INT(osw_table_sort(&t, OSW_C_CALLSIGN), 0);
    T_ASSERT(t.row[0].id == 11 && t.row[1].id == 12 && t.row[2].id == 13); /* capitals or not */
    T_ASSERT(osw_table_at(&t, 1)->session == 12);

    T_CASE("sweatbox window: the chosen one stays so while it is there");
    plane(3, 14, "AAL9", OA_SBX_ST_PARKED, 0);
    T_EQ_INT(osw_table_set(&t, ac, 4), 0);
    T_ASSERT(t.row[0].id == 14 && t.chosen == 12 && osw_table_find(&t, 12) == 2);
    T_EQ_INT(osw_table_set(&t, ac, 1), 0);
    T_ASSERT(t.chosen == 0 && t.n == 1);
    T_EQ_INT(osw_table_find(&t, 0), 1);

    T_CASE("sweatbox window: typing a callsign");
    T_EQ_INT(osw_table_set(&t, ac, 4), 0);
    T_EQ_INT(osw_table_type(&t, 0, "e"), 2);
    T_EQ_INT(osw_table_type(&t, 3, "EIN"), 2);
    T_EQ_INT(osw_table_type(&t, 0, "X"), 4);

    T_CASE("sweatbox window: many, and text of any length");
    for (i = 0; i < 300; i++) {
        char cs[16];
        (void)snprintf(cs, sizeof cs, "T%03u", (unsigned)((i * 37u) % 300u));
        plane(i, 100 + i, cs, (int)(i % 20u), (int)(i % 7u) * 100);
        memset(ac[i].todo, 'x', sizeof ac[i].todo - 1u);
        memset(ac[i].status, 0xc3, sizeof ac[i].status - 1u); /* no UTF-8 */
    }
    T_EQ_INT(osw_table_sort(&t, OSW_C_ALT), 0);
    T_EQ_INT(osw_table_set(&t, ac, 300), 0);
    for (i = 1; i < 300; i++)
        T_ASSERT(osw_table_at(&t, i - 1u)->alt_ft <= osw_table_at(&t, i)->alt_ft);
    T_EQ_INT(strlen(t.row[0].cell[OSW_C_TODO]), OSW_CELL - 1u);
    osw_table_free(&t);
    T_ASSERT(t.n == 0 && t.raw == NULL);
}

/* ---- files -------------------------------------------------------------------------------- */

static void test_files(void)
{
    static const struct { const char *path, *name; int kind; } t[] = {
        {"C:\\Users\\x\\EIDW.airport.json", "EIDW", OA_SBX_AIRPORT},
        {"EIDW.APT", "EIDW", OA_SBX_AIRPORT},
        {"/home/x/Morning rush (2).Scenario.JSON", "Morning rush (2)", OA_SBX_SCENARIO},
        {"\\\\server\\share\\a.b.air", "a.b", OA_SBX_SCENARIO},
        {"D:thing.json", "thing", 0},
        {"notes.txt", "notes.txt", 0},
        {" .hidden .apt", "hidden", OA_SBX_AIRPORT},
        {"Z\xc3\xbcrich & co.air", "Z_rich _ co", OA_SBX_SCENARIO},
    };
    char n[OA_SBX_NAME_MAX + 1u], longest[200], d[200];
    oa_sbx_file f[3];
    oa_sbx_progress p;
    size_t i;
    int kind;
    T_CASE("sweatbox window: what a file is called on the server");
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        T_EQ_INT(osw_library_name(t[i].path, n, &kind), 0);
        T_EQ_STR(n, t[i].name);
        T_EQ_INT(kind, t[i].kind);
    }
    T_EQ_INT(osw_library_name("C:\\x\\.apt", n, &kind), -1);
    T_EQ_INT(osw_library_name("", n, &kind), -1);
    memset(longest, 'a', sizeof longest - 5u);
    memcpy(longest + sizeof longest - 5u, ".air", 5);
    T_EQ_INT(osw_library_name(longest, n, &kind), 0);
    T_ASSERT(strlen(n) == OA_SBX_NAME_MAX && kind == OA_SBX_SCENARIO);

    T_CASE("sweatbox window: somebody else's file is not replaced");
    memset(f, 0, sizeof f);
    for (i = 0; i < 3; i++)
        f[i].kind = OA_SBX_AIRPORT;
    name(f[0].name, sizeof f[0].name, "eidw");
    name(f[1].name, sizeof f[1].name, "EIDW (2)");
    name(f[2].name, sizeof f[2].name, n);
    name(n, sizeof n, "EIDW");
    T_EQ_INT(osw_free_name(n, OA_SBX_SCENARIO, f, 3), 0);
    T_EQ_STR(n, "EIDW");
    T_EQ_INT(osw_free_name(n, OA_SBX_AIRPORT, f, 3), 0);
    T_EQ_STR(n, "EIDW (3)");
    f[0].mine = 1;
    name(n, sizeof n, "EIDW");
    T_EQ_INT(osw_free_name(n, OA_SBX_AIRPORT, f, 3), 1);
    T_EQ_STR(n, "EIDW");
    name(n, sizeof n, f[2].name);
    T_EQ_INT(osw_free_name(n, OA_SBX_AIRPORT, f, 3), 0);
    T_ASSERT(strlen(n) == OA_SBX_NAME_MAX && strcmp(n + OA_SBX_NAME_MAX - 5u, "a (2)") == 0);

    T_CASE("sweatbox window: a file on disk, and on its way");
    osw_disk_name("EIDW", OA_SBX_AIRPORT, d, sizeof d);
    T_EQ_STR(d, "EIDW.airport.json");
    osw_disk_name("a.scenario.json", OA_SBX_SCENARIO, d, sizeof d);
    T_EQ_STR(d, "a.scenario.json");
    memset(&p, 0, sizeof p);
    p.state = OA_SBX_P_RUNNING;
    p.all = 1024 * 1024;
    p.done = 2048;
    osw_file_text(1, "EIDW", &p, d, sizeof d);
    T_EQ_STR(d, FILLED(T(adapters_sweatbox_file_sending_part), "EIDW", 2u, 1024u));
    p.done = p.all;
    osw_file_text(1, "EIDW", &p, d, sizeof d);
    T_EQ_STR(d, FILLED(T(adapters_sweatbox_file_checked), "EIDW"));
    osw_file_text(0, "EIDW", &p, d, sizeof d);
    T_EQ_STR(d, FILLED(T(adapters_sweatbox_file_fetching), "EIDW"));
    p.state = OA_SBX_P_REFUSED;
    osw_file_text(1, "EIDW", &p, d, sizeof d);
    T_EQ_STR(d, FILLED(T(adapters_sweatbox_file_not_stored), "EIDW"));
    osw_file_text(0, "EIDW", &p, d, sizeof d);
    T_EQ_STR(d, FILLED(T(adapters_sweatbox_file_not_arrived), "EIDW"));
    p.state = OA_SBX_P_DONE;
    osw_file_text(0, "EIDW", &p, d, sizeof d);
    T_EQ_STR(d, FILLED(T(adapters_sweatbox_file_fetched), "EIDW"));
    osw_file_text(1, "EIDW", &p, d, sizeof d);
    T_EQ_STR(d, FILLED(T(adapters_sweatbox_file_stored), "EIDW"));
}

/* ---- the conversation ------------------------------------------------------------------------ */

static const char *shown(int kind, const char *cs, const char *text)
{
    static char out[1200];
    static oa_sbx_line l;
    memset(&l, 0, sizeof l);
    l.kind = kind;
    name(l.callsign, sizeof l.callsign, cs);
    name(l.text, sizeof l.text, text);
    osw_line_text(&l, 13 * 3600 + 5 * 60 + 59, out, sizeof out);
    return out;
}

static void test_conversation(void)
{
    osw_history h;
    oa_sbx_completion c;
    char out[24], error[100];
    const char *p;
    size_t i, at = 0;
    T_CASE("sweatbox window: the conversation");
    T_EQ_STR(shown(OA_SBX_L_SENT, "EIN123", "cto"), "13:05  > EIN123, cto");
    T_EQ_STR(shown(OA_SBX_L_SENT, "", "who"), "13:05  > who");
    T_EQ_STR(shown(OA_SBX_L_OK, "EIN123", ""), "");
    T_EQ_STR(shown(OA_SBX_L_OK, "", "Stored."), "13:05      Stored.");
    (void)text_snprintf(error, sizeof error, T(adapters_sweatbox_error), "No.");
    T_EQ_STR(shown(OA_SBX_L_ERROR, "", "No."), FILLED("13:05      %s", error));
    T_EQ_STR(shown(OA_SBX_L_REPORT, "EIN123", "Holding short of 28L"), "13:05  EIN123: Holding short of 28L");
    T_EQ_STR(shown(OA_SBX_L_NOTICE, "", "100% %s"), "13:05  100% %s");

    T_CASE("sweatbox window: lines that were sent before");
    memset(&h, 0, sizeof h);
    T_ASSERT(osw_history_step(&h, -1, "x") == NULL && osw_history_step(&h, 1, "x") == NULL);
    osw_history_add(&h, "one");
    osw_history_add(&h, "two");
    osw_history_add(&h, "two");
    osw_history_add(&h, "");
    T_EQ_INT(h.n, 2);
    p = osw_history_step(&h, -1, "dra");
    T_ASSERT(p != NULL && strcmp(p, "two") == 0);
    p = osw_history_step(&h, -1, "two");
    T_ASSERT(p != NULL && strcmp(p, "one") == 0);
    T_ASSERT(osw_history_step(&h, -1, "one") == NULL);
    p = osw_history_step(&h, 1, "one");
    T_ASSERT(p != NULL && strcmp(p, "two") == 0);
    p = osw_history_step(&h, 1, "two");
    T_ASSERT(p != NULL && strcmp(p, "dra") == 0);
    T_ASSERT(osw_history_step(&h, 1, "dra") == NULL);
    for (i = 0; i < 2u * OSW_HISTORY; i++) {
        (void)snprintf(out, sizeof out, "%u", (unsigned)i);
        osw_history_add(&h, out);
    }
    T_ASSERT(h.n == OSW_HISTORY && strcmp(h.line[0], "50") == 0);
    osw_history_free(&h);

    T_CASE("sweatbox window: lines for the aircraft that is chosen");
    {
        oa_sbx_command cmd[200]; /* what the window has room for: HELP in adapters/native/sweatbox_win.c */
        for (i = 0; i < 200 && oa_sweatbox_help(i, &cmd[i], sizeof cmd[i]) == 0; i++) {
        }
        T_ASSERT(i > 50 && i < 200);
        T_ASSERT(osw_for_aircraft(cmd, i, "cto") && osw_for_aircraft(cmd, i, " CTO 120") && osw_for_aircraft(cmd, i, "ph"));
        T_ASSERT(osw_for_aircraft(cmd, i, "in 30 cto") && osw_for_aircraft(cmd, i, "hold; p") && osw_for_aircraft(cmd, i, "slow 90"));
        T_ASSERT(osw_for_aircraft(cmd, i, "at dub fh 120") && osw_for_aircraft(cmd, i, "in 30 at 5000 app 28l") && !osw_for_aircraft(cmd, i, "procs"));
        T_ASSERT(!osw_for_aircraft(cmd, i, "p") && !osw_for_aircraft(cmd, i, "open hold") && !osw_for_aircraft(cmd, i, ""));
        T_ASSERT(!osw_for_aircraft(cmd, i, "EIN123, cto") && !osw_for_aircraft(cmd, i, "nonsense") && !osw_for_aircraft(cmd, i, "in 30 p"));
        T_ASSERT(osw_for_aircraft(cmd, i, "on course") && osw_for_aircraft(cmd, i, "Resume own navigation") && osw_for_aircraft(cmd, i, "in 5 as filed"));
        T_ASSERT(!osw_for_aircraft(cmd, i, "resume exam") && !osw_for_aircraft(cmd, i, "on") && !osw_for_aircraft(cmd, i, "resume"));
        T_ASSERT(!osw_for_aircraft(cmd, i, "in 30") && !osw_for_aircraft(cmd, i, "in"));
    }

    T_CASE("sweatbox window: a completion goes into the line");
    memset(&c, 0, sizeof c);
    c.at = 8;
    name(c.text, sizeof c.text, "taxi ");
    T_EQ_INT(osw_complete("EIN123, ta", 10, &c, out, sizeof out, &at), 0);
    T_EQ_STR(out, "EIN123, taxi ");
    T_EQ_INT(at, 13);
    c.at = 0;
    T_EQ_INT(osw_complete("t; hold", 1, &c, out, sizeof out, &at), 0);
    T_EQ_STR(out, "taxi ; hold");
    T_EQ_INT(at, 5);
    T_EQ_INT(osw_complete("t a line that is too long", 1, &c, out, sizeof out, &at), -1);
    T_EQ_INT(osw_complete("t", 2, &c, out, sizeof out, &at), -1);
    c.at = 3;
    T_EQ_INT(osw_complete("tax", 1, &c, out, sizeof out, &at), -1);
}

/* ---- its place --------------------------------------------------------------------------------- */

static void test_place(void)
{
    static const char *const bad[] = {"", "v1", "v2 1 1 800 600 96 0 0 0 0 1 1 1 1 1 1 1", "v1 1 1 800 600 96 0 0 0 0 1 1 1 1 1 1",
                                      "v1 1 1 0 600 96 0 0 0 0 1 1 1 1 1 1 1", "v1 1 1 800 600 9 0 0 0 0 1 1 1 1 1 1 1",
                                      "v1 1 1 800 600 96 0 0 7 0 1 1 1 1 1 1 1", "v1 1 1 800 600 96 0 0 0 0 1 1 1 1 1 1 -1",
                                      "v1 1 1 800 99999999999 96 0 0 0 0 1 1 1 1 1 1 1"};
    osw_place p, q;
    char t[300];
    int n;
    size_t i;
    T_CASE("sweatbox window: it remembers its place");
    osw_place_default(&p);
    T_ASSERT(p.w == 0 && p.width[OSW_C_STATUS] == 180);
    p.x = -1200;
    p.y = 40;
    p.w = 900;
    p.h = 700;
    p.dpi = 144;
    p.on_top = 1;
    p.col = OSW_C_TODO;
    p.down = 1;
    p.width[0] = 99;
    n = osw_place_write(&p, t, sizeof t);
    T_EQ_INT(osw_place_read(t, (size_t)n, &q), 0);
    T_ASSERT(memcmp(&p, &q, sizeof p) == 0);
    T_EQ_INT(osw_place_read(t, (size_t)n - 1u, &q), 0); /* without the end of the line */
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        T_EQ_INT(osw_place_read(bad[i], strlen(bad[i]), &q), -1);
        T_ASSERT(q.w == 0 && q.dpi == 96);
    }
    T_CASE("sweatbox window: on a monitor that is there");
    osw_place_fit(&p, 0, 0, 1920, 1040);
    T_ASSERT(p.x == 0 && p.y == 40 && p.w == 900);
    p.x = 1800;
    p.y = 900;
    osw_place_fit(&p, 0, 0, 1920, 1040);
    T_ASSERT(p.x == 1020 && p.y == 340);
    osw_place_fit(&p, 100, 20, 800, 600);
    T_ASSERT(p.x == 100 && p.y == 20 && p.w == 700 && p.h == 580);
}

void suite_adapter_window(void)
{
    test_layout();
    test_state();
    test_table();
    test_files();
    test_conversation();
    test_place();
}
