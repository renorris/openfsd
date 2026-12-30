/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Airports by code or name, and which one the map is at (gui/sbxplace.h). Every airport here is made up. */
#include <stdio.h>
#include <string.h>

#include "gui/sbxplace.h"
#include "harness.h"
#include "sweatbox/aptdat.h"
#include "suites.h"

/* ---- the airports that a server knows, as X-Plane's data has them ---- */

static void airport(buf *b, const char *icao, const char *faa, const char *name, double lat, double lon, int tower, int kind)
{
    char z[600];
    snprintf(z, sizeof z,
             "%d 100 %d 0 %s %s\n1302 icao_code %s\n%s%s%s1302 datum_lat %.6f\n1302 datum_lon %.6f\n%s"
             "100 45.00 1 0 0.25 1 3 1 09 %.6f %.6f 0 60 3 0 0 1 27 %.6f %.6f 0 60 3 0 0 1\n",
             kind, tower, icao, name, icao, faa[0] ? "1302 faa_code " : "", faa, faa[0] ? "\n" : "", lat, lon,
             tower ? "1054 118500 TOWER\n" : "", lat, lon, lat, lon + 0.02);
    buf_puts(b, z);
}

static aptdat_index *list(void)
{
    aptdat_index *x = aptdat_index_new();
    buf b;
    buf_init(&b, 1u << 20);
    buf_puts(&b, "I\n1200 made up\n\n");
    airport(&b, "XXDA", "", "Alder Field", 5.0, 88.0, 1, 1);
    airport(&b, "XXDB", "DBE", "Santa Birch", 6.0, 88.0, 1, 1);
    airport(&b, "SANX", "", "Cedar", 7.0, 88.0, 0, 1);        /* its code begins like the names below */
    airport(&b, "XXDD", "", "San Dogwood Intl", 8.0, 88.0, 1, 1);
    airport(&b, "XXDE", "", "Old Sandbank", 9.0, 88.0, 0, 1);
    airport(&b, "XXDF", "", "San Dogwood Water", 8.0, 88.01, 1, 16);
    airport(&b, "XXDG", "", "Elm strip", 5.02, 88.0, 0, 1);
    buf_puts(&b, "99\n");
    T_ASSERT(x != NULL && aptdat_index_feed(x, b.p, b.len) == 0 && aptdat_index_done(x) == 0);
    T_EQ_INT(aptdat_index_count(x), 7);
    buf_free(&b);
    return x;
}

/* ---- a session ---- */

static sbxc_airport apt[4];
static v2_sbx_file file[4];
static sbxc_view view;

static void put(int i, const char *icao, const char *name, double lat, double lon, int worked, int aircraft, int waiting)
{
    memset(&apt[i], 0, sizeof apt[i]);
    snprintf(apt[i].r.icao, sizeof apt[i].r.icao, "%s", icao);
    snprintf(apt[i].r.name, sizeof apt[i].r.name, "%s", name);
    apt[i].r.lat_e7 = (int32_t)(lat * 1e7);
    apt[i].r.lon_e7 = (int32_t)(lon * 1e7);
    apt[i].r.primary = i == 0;
    apt[i].r.worked = (uint8_t)worked;
    apt[i].r.aircraft = (uint32_t)aircraft;
    apt[i].r.waiting = (uint32_t)waiting;
}

static void shelf(int i, const char *name, const char *icao)
{
    memset(&file[i], 0, sizeof file[i]);
    file[i].kind = V2_SBX_F_AIRPORT;
    snprintf(file[i].name, sizeof file[i].name, "%s", name);
    snprintf(file[i].icao, sizeof file[i].icao, "%s", icao);
}

static void nothing(void)
{
    memset(&view, 0, sizeof view);
    view.airports = apt;
    view.files = file;
}

static void one(void)
{
    nothing();
    put(0, "XXDA", "Alder Field", 5.0, 88.0, 1, 17, 1);
    view.nairports = 1;
}

static void three(void)
{
    one();
    put(1, "XXDB", "", 6.0, 88.0, 0, 0, 0);
    put(2, "XXDD", "San Dogwood Intl", 8.0, 88.0, 1, 3, 1);
    view.nairports = 3;
}

/* The server's answer to this. */
static v2_sbx_found answer;
static char answers[64];

static const v2_sbx_found *hits(const aptdat_index *x, const aptdat_entry *const *e, size_t n)
{
    size_t i;
    memset(&answer, 0, sizeof answer);
    for (i = 0; i < n; i++) {
        v2_sbx_hit *h = &answer.hit[answer.nhit++];
        snprintf(h->icao, sizeof h->icao, "%s", e[i]->icao);
        snprintf(h->name, sizeof h->name, "%.47s", e[i]->name);
        h->lat_e7 = (int32_t)(e[i]->lat * 1e7f);
        h->lon_e7 = (int32_t)(e[i]->lon * 1e7f);
    }
    view.source.state = x != NULL ? V2_SBX_SOURCE_READY : V2_SBX_SOURCE_COMING;
    return x != NULL ? &answer : NULL;
}

static const v2_sbx_found *ask(const char *text, const aptdat_index *x)
{
    const aptdat_entry *e[V2_SBX_FOUND_MAX];
    snprintf(answers, sizeof answers, "%s", text);
    return hits(x, e, x != NULL ? aptdat_index_search(x, text, e, V2_SBX_FOUND_MAX) : 0);
}

/* What is found, as "XXDA* XXDB": * in the session, + of the library, ? a guess. */
static const char *found(const char *text, const aptdat_index *x)
{
    static char z[300];
    spl_row r[20];
    size_t i, n = spl_find(text, &view, ask(text, x), answers, r, 20);
    z[0] = '\0';
    for (i = 0; i < n; i++)
        snprintf(z + strlen(z), sizeof z - strlen(z), "%s%.7s%s", i ? " " : "", r[i].icao, r[i].here ? "*" : r[i].library ? "+" : r[i].guess ? "?" : "");
    return z;
}

/* The command after a text and Enter. */
static const char *enter(const char *text, const aptdat_index *x, int look)
{
    static char z[100];
    spl_row r[20];
    size_t n = spl_find(text, &view, ask(text, x), answers, r, 20);
    z[0] = '\0';
    if (n > 0)
        T_EQ_INT(spl_line(&r[spl_best(text, r, n)], look, z, sizeof z), 1);
    return z;
}

static void test_find(void)
{
    aptdat_index *x = list();
    spl_row r[3];
    size_t n;
    T_CASE("without a session");
    nothing();
    T_EQ_STR(found("", x), "");
    T_EQ_STR(found("xxda", x), "XXDA");
    T_EQ_STR(found("  xxda ", x), "XXDA");
    T_EQ_STR(enter("xxda", x, 0), "airport XXDA");
    T_EQ_STR(enter("xxda", x, 1), "center XXDA");
    T_EQ_STR(enter("dbe", x, 0), "airport XXDB"); /* the code of its country */
    T_EQ_STR(enter("alder", x, 0), "airport XXDA");
    T_CASE("a tower before the rest");
    T_EQ_STR(found("san d", x), "XXDD XXDF");
    n = spl_find("san", &view, ask("san", x), answers, r, 3);
    T_EQ_INT(n, 3);
    T_CASE("while the answer is on its way, what still fits of the one before");
    (void)ask("san", x);
    n = spl_find("san dog", &view, &answer, answers, r, 3);
    T_EQ_INT(n, 2);
    T_ASSERT(n == 2 && strcmp(r[0].icao, "XXDD") == 0 && strcmp(r[1].icao, "XXDF") == 0);
    T_EQ_INT(spl_find("alder", &view, &answer, answers, r, 3), 0);
    T_EQ_INT(spl_find("alde", &view, &answer, answers, r, 3), 1); /* these four letters may be one */
    T_ASSERT(r[0].guess);
    T_CASE("that code before all");
    T_EQ_STR(enter("sanx", x, 0), "airport SANX");
    T_CASE("the library: what somebody stored goes first");
    shelf(0, "XXDE", "XXDE");
    shelf(1, "Night lesson", "XXDA");
    view.nfiles = 2;
    T_EQ_STR(found("", x), "XXDE+ XXDA+");
    T_EQ_STR(enter("night", x, 0), "airport Night lesson");
    T_EQ_STR(enter("night", x, 1), "center XXDA");
    T_EQ_STR(enter("old", x, 0), "airport XXDE");
    T_CASE("a file that is no airport");
    file[0].kind = V2_SBX_F_SCENARIO;
    T_EQ_STR(found("", x), "XXDA+");
    aptdat_index_free(x);
}

static void test_guess(void)
{
    aptdat_index *x = list();
    spl_row r[3];
    T_CASE("nobody here has it");
    nothing();
    T_EQ_STR(found("kabc", NULL), "KABC?");
    T_EQ_STR(enter("kabc", NULL, 0), "airport KABC");
    T_EQ_STR(found("kabc", x), ""); /* the server has all of them, and not this one */
    (void)ask("kabc", x);
    answer.coming = 1;
    T_EQ_INT(spl_find("kabc", &view, &answer, answers, r, 3), 1);
    view.source.state = V2_SBX_SOURCE_OFF; /* there is nobody to ask */
    T_EQ_INT(spl_find("kabc", &view, NULL, "", r, 3), 0);
    T_EQ_STR(found("kab", NULL), "");
    T_EQ_STR(found("kabcd", NULL), "");
    T_EQ_STR(found("k bc", NULL), "");
    T_EQ_STR(found("1234", NULL), "");
    T_EQ_STR(found("", NULL), "");
    T_CASE("four letters of a name: that is meant first");
    T_EQ_STR(found("dogw", x), "XXDD XXDF");
    T_EQ_STR(enter("dogw", x, 0), "airport XXDD");
    aptdat_index_free(x);
}

static void test_session(void)
{
    aptdat_index *x = list();
    spl_row r[8];
    size_t n;
    T_CASE("in the session first, and once");
    three();
    T_EQ_STR(found("", x), "XXDA* XXDD* XXDB*"); /* who runs by itself is last */
    n = spl_find("", &view, NULL, "", r, 8);
    T_EQ_INT(n, 3);
    T_ASSERT(r[0].primary && r[0].worked && r[0].aircraft == 17 && r[0].waiting == 1 && !r[2].worked);
    T_EQ_STR(r[2].icao, "XXDB");
    T_EQ_STR(found("xxd", x), "XXDA* XXDD* XXDB* XXDF XXDE XXDG");
    T_EQ_STR(found("dogwood", x), "XXDD* XXDF");
    T_CASE("the code exactly goes before a name in the session");
    put(1, "XXDB", "Not sanx", 6.0, 88.0, 1, 0, 0);
    T_EQ_STR(enter("sanx", x, 0), "airport SANX");
    T_CASE("another file of an airport that is here can be chosen");
    shelf(0, "XXDA", "XXDA");
    shelf(1, "Alder at night", "XXDA");
    view.nfiles = 2;
    T_EQ_STR(found("xxda", x), "XXDA* XXDA+");
    T_EQ_STR(enter("xxda", x, 0), "airport XXDA");
    snprintf(apt[0].r.file, sizeof apt[0].r.file, "Alder at night"); /* and when it is in use the other one is */
    n = spl_find("xxda", &view, ask("xxda", x), answers, r, 8);
    T_EQ_INT(n, 2);
    T_ASSERT(r[1].library && r[1].file[0] == '\0');
    T_CASE("no room for all");
    T_EQ_INT(spl_find("xxd", &view, ask("xxd", x), answers, r, 2), 2);
    T_EQ_INT(spl_find("qqqq", &view, NULL, "", r, 0), 0);
    aptdat_index_free(x);
}

static const char *named(const char *icao, const char *what)
{
    static char z[60];
    spl_name(&view, icao, what, z, sizeof z);
    return z;
}

static void test_names(void)
{
    T_CASE("one airport: no code");
    one();
    T_EQ_INT(spl_several(&view), 0);
    T_EQ_STR(named("XXDA", "28r"), "28r");
    T_EQ_STR(named("", "@b12"), "@b12");
    T_ASSERT(spl_next(&view, "XXDA") == NULL);
    T_CASE("several");
    three();
    T_EQ_INT(spl_several(&view), 1);
    T_EQ_STR(named("XXDD", "28r"), "xxdd/28r");
    T_EQ_STR(named("XXDD", "@b12"), "@xxdd/b12");
    T_EQ_STR(named("", "ils28r"), "xxda/ils28r");
    T_ASSERT(spl_next(&view, "XXDA") == &apt[2] && spl_next(&view, "XXDD") == &apt[0] && spl_next(&view, "XXDB") == &apt[2]);
    T_ASSERT(spl_next(&view, "") == &apt[0]);
    T_CASE("the others are only there");
    put(2, "XXDD", "San Dogwood Intl", 8.0, 88.0, 0, 0, 0);
    T_EQ_INT(spl_several(&view), 0);
    T_ASSERT(spl_next(&view, "XXDA") == NULL && spl_next(&view, "XXDD") == &apt[0]);
}

static sbx_pt pt(double lat, double lon)
{
    sbx_pt p;
    p.lat = lat;
    p.lon = lon;
    return p;
}

static const v2_sbx_found *around(const aptdat_index *x, sbx_pt p)
{
    const aptdat_entry *e[V2_SBX_FOUND_MAX];
    return hits(x, e, aptdat_index_around(x, p, 3.0, e, V2_SBX_FOUND_MAX));
}

static void test_looks_at(void)
{
    aptdat_index *x = list();
    const v2_sbx_hit *e;
    T_CASE("what somebody looks at");
    e = spl_looks_at(around(x, pt(5.01, 88.0)), pt(5.01, 88.0), 5.0);
    T_ASSERT(answer.nhit == 2 && e != NULL && strcmp(e->icao, "XXDA") == 0); /* the strip is as near, and has no tower */
    e = spl_looks_at(around(x, pt(8.0, 88.012)), pt(8.0, 88.012), 5.0);
    T_ASSERT(answer.nhit == 1 && e != NULL && strcmp(e->icao, "XXDD") == 0); /* the other one is on water */
    T_ASSERT(around(x, pt(5.2, 88.0)) != NULL && answer.nhit == 0);
    (void)around(x, pt(5.0, 88.0));
    T_ASSERT(spl_looks_at(&answer, pt(5.0, 88.0), 5.0) != NULL && spl_looks_at(&answer, pt(5.2, 88.0), 5.0) == NULL);
    T_ASSERT(spl_looks_at(&answer, pt(5.0, 88.0), 60.0) == NULL && spl_looks_at(NULL, pt(5.0, 88.0), 5.0) == NULL);
    aptdat_index_free(x);
}

void suite_gui_sbxplace(void)
{
    test_find();
    test_guess();
    test_session();
    test_names();
    test_looks_at();
}
