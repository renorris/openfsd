/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Airports from an apt.dat (src/sweatbox/aptindex.c, aptdat.c, aptconv.c). The
 * file is one of ours, about airports that do not exist; tests/bench/aptdat-check.c
 * does this with the real one. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "sbx_text.h"
#include "suites.h"

#include "core/buf.h"
#include "sweatbox/aptdat.h"
#include "sweatbox/aptname.h"
#include "sweatbox/native.h"
#include "sweatbox/sim.h"
#include "text/sweatbox.h"

#define FIXTURE "tests/fixtures/sweatbox/made-up.apt.dat"

static char *slurp(size_t *n)
{
    char *b = malloc(100000);
    FILE *f = fopen(FIXTURE, "rb");
    *n = f != NULL && b != NULL ? fread(b, 1, 100000, f) : 0;
    if (f == NULL)
        t_fail(__FILE__, __LINE__, "cannot open %s", FIXTURE);
    else
        fclose(f);
    return b;
}

static aptdat_index *feed(const char *p, size_t n, size_t piece)
{
    aptdat_index *x = aptdat_index_new();
    size_t i;
    for (i = 0; x != NULL && i < n; i += piece)
        T_EQ_INT(aptdat_index_feed(x, p + i, n - i < piece ? n - i : piece), 0);
    return x;
}

static int same_entry(const aptdat_entry *a, const aptdat_entry *b)
{
    return strcmp(a->id, b->id) == 0 && strcmp(a->icao, b->icao) == 0 && strcmp(a->faa, b->faa) == 0 &&
           strcmp(a->name, b->name) == 0 && a->off == b->off && a->len == b->len && a->lat == b->lat && a->lon == b->lon &&
           a->elev_ft == b->elev_ft && a->kind == b->kind && a->towered == b->towered && a->runways == b->runways &&
           a->taxi_edges == b->taxi_edges && a->ramps == b->ramps;
}

static int same_index(const aptdat_index *a, const aptdat_index *b)
{
    size_t i;
    if (aptdat_index_count(a) != aptdat_index_count(b))
        return 0;
    for (i = 0; i < aptdat_index_count(a); i++)
        if (!same_entry(aptdat_index_at(a, i), aptdat_index_at(b, i)))
            return 0;
    return 1;
}

static const char *first(const aptdat_index *x, const char *text)
{
    const aptdat_entry *e[4];
    return aptdat_index_search(x, text, e, 4) > 0 ? e[0]->id : "";
}

static sbx_pt there(double lat, double lon)
{
    sbx_pt p;
    p.lat = lat;
    p.lon = lon;
    return p;
}

static void test_index(const char *text, size_t n)
{
    char line[400];
    static const size_t pieces[] = {1, 2, 7, 64, 1000};
    aptdat_index *x, *y;
    const aptdat_entry *e, *found[8];
    size_t i, k, m;
    char *crlf;
    buf b;

    T_CASE("the index");
    x = feed(text, n, n);
    T_EQ_INT(aptdat_index_done(x), 0);
    T_EQ_INT(aptdat_index_fed(x), n);
    T_EQ_INT(aptdat_index_count(x), 4); /* those whose first row says which it is */
    e = aptdat_index_find(x, "ZZMA");
    T_ASSERT(e != NULL);
    if (e == NULL)
        return;
    T_EQ_STR(e->name, "Merrow Field");
    T_EQ_STR(e->icao, "ZZMA");
    T_EQ_STR(e->faa, "MRW");
    /* rows are counted, also the one of each that makes no sense */
    T_ASSERT(e->kind == 1 && e->towered && e->runways == 3 && e->ramps == 10 && e->elev_ft == 312);
    T_ASSERT(e->lat == 5.0f && e->lon == 88.0f);
    T_ASSERT(memcmp(text + e->off, "1 312 1 0 ZZMA", 14) == 0);
    T_ASSERT(e->off + e->len <= n && memcmp(text + e->off + e->len, "1 45 0 0 ZZSM", 13) == 0);
    T_ASSERT(aptdat_index_find(x, "zzma") == e && aptdat_index_find(x, "mrw") == e);
    e = aptdat_index_find(x, "ZSM");
    T_ASSERT(e != NULL && strcmp(e->id, "ZZSM") == 0 && !e->towered && e->runways == 1 && e->taxi_edges == 4);
    e = aptdat_index_find(x, "ZZSP");
    T_ASSERT(e != NULL && e->kind == 16 && e->runways == 1);
    e = aptdat_index_find(x, "ZZHP");
    T_ASSERT(e != NULL && e->kind == 17 && e->runways == 0);
    T_ASSERT(aptdat_index_find(x, "") == NULL && aptdat_index_find(x, "ZZ") == NULL && aptdat_index_find(x, "ZZMAZZMAZZMA") == NULL);

    T_CASE("near a place");
    T_ASSERT(aptdat_index_around(x, there(5.0, 88.0), 5, found, 8) == 1 && strcmp(found[0]->id, "ZZMA") == 0);
    T_ASSERT(aptdat_index_around(x, there(5.0, 88.5), 5, found, 8) == 0 && aptdat_index_around(NULL, there(5.0, 88.0), 5, found, 8) == 0);
    T_ASSERT(aptdat_index_around(x, there(5.0, 88.0), 5, found, 0) == 0);
    m = (size_t)snprintf(line, sizeof line, "A\n1200 made up\n\n1 10 0 0 XXWA West\n100 30 1 0 0.25 0 2 0 9 5.0 179.98 0 0 2 0 0 0 27 5.0 179.99 0 0 2 0 0 0\n"
        "\n1 10 0 0 XXWB East\n100 30 1 0 0.25 0 2 0 9 5.0 -179.99 0 0 2 0 0 0 27 5.0 -179.98 0 0 2 0 0 0\n\n99\n");
    y = feed(line, m, m);
    T_EQ_INT(aptdat_index_done(y), 0);
    T_EQ_INT(aptdat_index_around(y, there(5.0, 179.995), 5, found, 8), 2); /* both sides of the date line */
    T_EQ_STR(found[0]->id, "XXWB");
    T_EQ_INT(aptdat_index_around(y, there(5.0, -179.995), 5, found, 1), 1);
    T_EQ_STR(found[0]->id, "XXWB");
    aptdat_index_free(y);

    T_CASE("searching");
    T_EQ_STR(first(x, "zzsm"), "ZZSM");
    T_EQ_STR(first(x, "merrow"), "ZZMA"); /* a tower first */
    T_EQ_INT(aptdat_index_search(x, "MERROW", found, 8), 3);
    T_EQ_INT(aptdat_index_search(x, "MERROW", found, 2), 2);
    T_EQ_INT(aptdat_index_search(x, "zz", found, 8), 4);
    T_EQ_STR(first(x, "hosp"), "ZZHP");
    T_EQ_STR(first(x, " str\xc3\xadp "), "ZZSM");
    T_EQ_INT(aptdat_index_search(x, "", found, 8), 0);
    T_EQ_INT(aptdat_index_search(x, "nowhere", found, 8), 0);

    T_CASE("in pieces");
    for (i = 0; i < sizeof pieces / sizeof pieces[0]; i++) {
        y = feed(text, n, pieces[i]);
        T_EQ_INT(aptdat_index_done(y), 0);
        T_ASSERT(same_index(x, y));
        aptdat_index_free(y);
    }
    T_CASE("rows longer than those that count");
    for (k = 0; k < 2; k++) { /* what is behind byte 512 is not looked at, however the file comes */
        buf_init(&b, 100000);
        buf_puts(&b, "I\n1200 made up\n1 12 0 0 ZZLG Long Rows\n1302 icao_code ");
        for (i = 0; i < (k ? 600u : 450u); i++)
            buf_putc(&b, ' ');
        buf_puts(&b, "ZZLO\n100 45 2 0 0.25 0 0 0 09 5 88 0 0 1 0 0 0 27 5 88.02 0 0 1 0 0 0\n99\n");
        y = feed(b.p, b.len, b.len);
        T_EQ_INT(aptdat_index_done(y), 0);
        T_EQ_INT(aptdat_index_count(y), 1);
        T_ASSERT((strcmp(aptdat_index_at(y, 0)->icao, "ZZLO") == 0) == (k == 0));
        for (i = 0; i < 3; i++) {
            aptdat_index *z = feed(b.p, b.len, pieces[i] * 7u);
            T_EQ_INT(aptdat_index_done(z), 0);
            T_ASSERT(same_index(y, z));
            aptdat_index_free(z);
        }
        aptdat_index_free(y);
        buf_free(&b);
    }
    T_CASE("lines that end in CR LF");
    crlf = malloc(2u * n);
    for (i = k = 0; crlf != NULL && i < n; i++) {
        if (text[i] == '\n')
            crlf[k++] = '\r';
        crlf[k++] = text[i];
    }
    for (i = 0; crlf != NULL && i < sizeof pieces / sizeof pieces[0]; i++) {
        y = feed(crlf, k, pieces[i]);
        T_EQ_INT(aptdat_index_done(y), 0);
        T_EQ_INT(aptdat_index_count(y), 4);
        e = aptdat_index_find(y, "ZZSP");
        T_ASSERT(e != NULL && memcmp(crlf + e->off, "16 0 0 0 ZZSP", 13) == 0 &&
                 memcmp(crlf + e->off + e->len, "17 90", 5) == 0);
        aptdat_index_free(y);
    }
    free(crlf);

    T_CASE("kept on disk");
    buf_init(&b, 1u << 20);
    T_EQ_INT(aptdat_index_save(x, n, 1234567890123, &b), 0);
    y = aptdat_index_load(buf_slice(&b), n, 1234567890123);
    T_ASSERT(y != NULL && same_index(x, y));
    T_ASSERT(y != NULL && aptdat_index_find(y, "mrw") != NULL);
    aptdat_index_free(y);
    T_ASSERT(aptdat_index_load(buf_slice(&b), n + 1u, 1234567890123) == NULL);
    T_ASSERT(aptdat_index_load(buf_slice(&b), n, 1234567890124) == NULL);
    for (m = 0; m < b.len; m++) { /* cut short, or a byte changed: made again, never half of it */
        y = aptdat_index_load(slice_make((const char *)b.p, m), n, 1234567890123);
        T_ASSERT(y == NULL);
        b.p[m] ^= 0x21;
        y = aptdat_index_load(buf_slice(&b), n, 1234567890123);
        T_ASSERT(y == NULL);
        b.p[m] ^= 0x21;
    }
    buf_free(&b);
    aptdat_index_free(x);

    T_CASE("what is not an apt.dat");
    x = feed("PK\003\004 something else\n1 2 3\n", 25, 5);
    T_EQ_INT(aptdat_index_done(x), -1);
    aptdat_index_free(x);
    x = aptdat_index_new();
    T_EQ_INT(aptdat_index_done(x), -1);
    aptdat_index_free(x);
}

static slice airport_text(const char *text, size_t n, const char *id)
{
    aptdat_index *x = feed(text, n, n);
    const aptdat_entry *e;
    slice s = slice_make(text, 0);
    if (aptdat_index_done(x) == 0 && (e = aptdat_index_find(x, id)) != NULL)
        s = slice_make(text + e->off, (size_t)e->len);
    aptdat_index_free(x);
    return s;
}

static void test_parse(slice text)
{
    aptdat_airport a;
    size_t i, named = 0, oneway = 0, on_runway = 0;
    double most = -90;
    T_CASE("the layout");
    T_EQ_INT(aptdat_parse(text, &a), 0);
    T_EQ_STR(a.info.id, "ZZMA");
    T_EQ_INT(a.nrw, 2);
    T_EQ_STR(a.rw[0].name[0], "09");
    T_EQ_STR(a.rw[1].name[1], "33");
    T_ASSERT(a.rw[0].displaced_m[0] == 150 && a.rw[0].displaced_m[1] == 0 && !a.rw[0].water);
    T_EQ_INT(a.nnode, 29);   /* the one at 95 north is not one */
    for (i = 0; i < a.nedge; i++) {
        named += a.edge[i].name[0] != '\0' && !a.edge[i].runway;
        on_runway += a.edge[i].runway;
        oneway += a.edge[i].oneway;
        T_ASSERT(a.edge[i].a < a.nnode && a.edge[i].b < a.nnode);
    }
    T_EQ_INT(a.nedge, 31);   /* no ground vehicles, nor the one to nowhere */
    T_EQ_INT(on_runway, 6);
    T_EQ_INT(oneway, 1);
    T_EQ_INT(named, 19);
    T_EQ_STR(a.edge[0].name, "09/27");
    T_EQ_STR(a.edge[0].active, "09,27");
    T_EQ_INT(a.nramp, 9);
    T_EQ_STR(a.ramp[0].name, "Gate A12");
    T_EQ_STR(a.ramp[0].operation, "airline");
    T_EQ_STR(a.ramp[0].airlines, "AAL,UAL");
    T_ASSERT(a.ramp[0].kind == 1 && a.ramp[0].width == 'C' && a.ramp[3].width == 0);
    T_EQ_STR(a.ramp[8].name, "");
    T_EQ_INT(a.nring, 2);
    T_ASSERT(!a.ring[0].hole && a.ring[1].hole && a.ring[1].npt == 4 && a.ring[0].npt > 10);
    for (i = 0; i < a.ring[0].npt; i++) /* the curve stays inside of its control point */
        most = a.ring[0].pt[i].lon > most ? a.ring[0].pt[i].lon : most;
    T_ASSERT(fabs((most - 88.0) * 364567.0 * cos(5 * 3.14159265 / 180) - 3700) < 2);
    T_EQ_INT(a.nfreq, 4);
    T_ASSERT(a.freq[0].khz == 123800 && a.freq[2].khz == 118300);
    T_EQ_STR(a.freq[2].name, "Merrow Tower");
    T_ASSERT(a.nhold >= 5 && a.transition_alt_ft == 18000);
    aptdat_free(&a);
    T_ASSERT(aptdat_parse(slice_cstr(""), &a) == -1 && aptdat_parse(slice_cstr("99\n"), &a) == -1);
    aptdat_free(&a);
}

static const sbx_surface *get(const sbx_apt *a, sbx_kind kind, const char *name)
{
    int at = sbx_apt_find(a, (int)kind, name, NULL);
    if (at < 0)
        t_fail(__FILE__, __LINE__, "%s is not there", name);
    return at < 0 ? NULL : &a->s[at];
}

/* That taxi route from a stand, as an operator says it. */
static void can_taxi(const sbx_apt *a, const char *stand, const char *path)
{
    const sbx_surface *s = get(a, SBX_PARKING, stand);
    char err[200] = "";
    sbx_route r;
    int rc = s != NULL ? sbx_route_plan(a, s->pt[0], NULL, 0, path, &r, TEXT_ENGLISH, err, sizeof err) : -1;
    t_checks++;
    if (rc != 0)
        t_fail(__FILE__, __LINE__, "from %s: taxi %s: %s", stand, path, err);
    else
        sbx_route_free(&r);
}

static void test_convert(slice text)
{
    static const char *const ways[][2] = {
        {"A12", "B A A1 9"},          /* the fork's other branch */
        {"14B", "B A A3 27"},
        {"TD1", "B LINK1 EXIT1 9"},   /* over the piece nobody named: that is B, too */
        {"HGR1", "B LINK1 A A2 9"},   /* A2 ends at the edge of the runway in the data */
        {"A12", "B A 15"},            /* A crosses 15/33, and has no node there */
        {"51R1", "B A 33 9"},         /* one runway to the other */
        {"51R2", "B A D"},
        {"GA9", "B LINK1 A T09"},
        {"A12", "B A A3 27 C1"},
    };
    aptdat_airport d;
    aptdat_options o;
    sbx_apt a, b;
    sbx_issues notes, check;
    const sbx_surface *s;
    char line[320], want[320];
    buf out;
    size_t i;
    T_CASE("an airport of it");
    sbx_issues_init(&notes);
    sbx_issues_init(&check);
    aptdat_options_init(&o);
    o.source = "X-Plane Scenery Gateway";
    o.license = "GPL 2.0";
    T_EQ_INT(aptdat_parse(text, &d), 0);
    T_EQ_INT(aptdat_convert(&d, &o, &a, &notes), 0);
    sbx_apt_check(&a, &check);
    T_EQ_INT(check.n, 0);
    for (i = 0; i < check.n; i++)
        t_fail(__FILE__, __LINE__, "%s", check.v[i].text);
    T_EQ_STR(a.icao, "ZZMA");
    T_EQ_STR(a.name, "Merrow Field");
    T_ASSERT(a.field_ft == 312 && a.pattern_ft == 1800);
    T_ASSERT(fabs(a.magvar - sbx_magvar_west(5, 88, 312, 2025)) < 0.1 && a.magvar != 0);
    T_ASSERT(a.nfreq == 3 && a.freq[2].khz == 118300); /* not the military's */
    T_EQ_STR(a.jets, "UAL,AAL,DAL,FDX");
    T_EQ_STR(a.turboprops, "EGF");
    T_ASSERT(a.lead != NULL && strstr(a.lead, "GNU General Public License") != NULL); /* what the licence is called */
    T_EQ_STR(a.lead != NULL ? a.lead : "", T(sweatbox_apt_import_origin));

    T_EQ_STR(a.credits.source, "X-Plane Scenery Gateway");
    T_EQ_STR(a.credits.license, "GPL 2.0");
    T_EQ_STR(a.credits.authors, "Ada Painter, Bo Surveyor");
    sbx_credits_text(&a.credits, 0, line, sizeof line);
    text_snprintf(want, sizeof want, TL(0, sweatbox_apt_credits_both), a.credits.source, a.credits.license, a.credits.authors);
    T_EQ_STR(line, want);

    T_CASE("its runways");
    s = get(&a, SBX_RUNWAY, "9");
    T_ASSERT(s != NULL && strcmp(s->name2, "27") == 0 && s->width_ft == 150 && s->displaced_ft[0] == 492 && s->displaced_ft[1] == 0);
    T_ASSERT(s != NULL && s->turnoff == SBX_TURNOFF_LEFT); /* where the stands are */
    T_ASSERT(s != NULL && s->npt == 5);                    /* ends, A2, EXIT1, 15/33 */
    s = get(&a, SBX_RUNWAY, "15");
    T_ASSERT(s != NULL && s->npt == 5 && !s->have_displaced); /* ends, LINK1, A, 9/27 */

    T_CASE("its taxiways");
    for (i = 0; i < sizeof ways / sizeof ways[0]; i++)
        can_taxi(&a, ways[i][0], ways[i][1]);
    s = get(&a, SBX_TAXIWAY, "A");
    T_ASSERT(s != NULL && s->npt == 6);   /* at A1, B, A2, LINK1, 15/33 and A3; the bend of a foot is gone */
    T_ASSERT(sbx_apt_find(&a, SBX_TAXIWAY, "LINK2", NULL) < 0 && sbx_apt_find(&a, SBX_TAXIWAY, "EXIT2", NULL) < 0);
    T_ASSERT(has_text(&notes, T(sweatbox_apt_import_taxiway_like_runway), "09", "T09"));
    T_ASSERT(has_text(&notes, T(sweatbox_apt_import_taxiway_renamed), "TWY C 1", "C1"));
    T_ASSERT(has_text(&notes, TN(sweatbox_apt_import_short_left_out, 2), 2u));

    T_CASE("its holds");
    s = get(&a, SBX_HOLD, "HA1");
    T_ASSERT(s != NULL && strcmp(s->hold_runway, "9") == 0 && fabs((s->pt[0].lat - 5) * 364567 - 250) < 2);
    get(&a, SBX_HOLD, "HA2");
    s = get(&a, SBX_HOLD, "HA3_2");
    T_ASSERT(s != NULL && s->hold == SBX_HOLD_ILS);
    s = get(&a, SBX_HOLD, "HC1");        /* nothing painted: from the runway's zone */
    T_ASSERT(s != NULL && strcmp(s->hold_runway, "9") == 0 && fabs((s->pt[0].lat - 5) * 364567 + 300) < 2);

    T_CASE("its stands");
    s = get(&a, SBX_PARKING, "14B");
    T_ASSERT(s != NULL && s->have_heading && s->heading == 0 && s->size == 'C');
    T_EQ_STR(s != NULL ? s->airlines : "", "UAL,DAL");
    s = get(&a, SBX_PARKING, "CARGO");
    T_ASSERT(s != NULL && s->size == 'E' && s->heading == 270);
    get(&a, SBX_PARKING, "TD2");

    T_CASE("its pavement");
    T_ASSERT(a.nring == 2 && !a.ring[0].hole && a.ring[1].hole && a.ring[1].npt == 4);

    T_CASE("as files");
    buf_init(&out, SBX_FILE_MAX);
    T_EQ_INT(sbx_airport_write(&a, &out), 0);
    T_EQ_INT(sbx_airport_read(buf_slice(&out), &b, NULL, NULL), 0);
    T_ASSERT(sbx_apt_equal(&a, &b));
    T_EQ_STR(b.credits.authors, a.credits.authors);
    b.credits.authors[0] = 'E';
    T_ASSERT(!sbx_apt_equal(&a, &b));
    sbx_apt_free(&b);
    buf_reset(&out);
    T_EQ_INT(sbx_apt_write(&a, &out, NULL), 0);
    T_EQ_INT(sbx_apt_read(buf_slice(&out), &b, NULL), 0);
    T_ASSERT(b.lead != NULL && strstr(b.lead, "Ada Painter, Bo Surveyor") != NULL); /* there as a comment */
    sbx_issues_free(&check);
    sbx_issues_init(&check);
    sbx_apt_check(&b, &check);
    T_EQ_INT(check.errors, 0);
    sbx_apt_free(&b);
    sbx_apt_free(&a);

    T_CASE("with less of it");
    o.name_unnamed = o.hold_points = o.ga_parking = o.gates = o.hangars = o.pavement = 0;
    o.magvar_west = -7.26;
    T_EQ_INT(aptdat_convert(&d, &o, &a, NULL), 0);
    T_ASSERT(a.magvar == -7.3 && a.nring == 0);
    T_ASSERT(a.credits.source[0] != '\0');
    T_ASSERT(sbx_apt_find(&a, SBX_TAXIWAY, "LINK1", NULL) < 0 && sbx_apt_find(&a, SBX_TAXIWAY, "EXIT1", NULL) < 0);
    for (i = 0; i < a.ns; i++)
        T_ASSERT(a.s[i].kind == SBX_RUNWAY || a.s[i].kind == SBX_TAXIWAY);
    sbx_apt_free(&a);
    aptdat_free(&d);
    buf_free(&out);
    sbx_issues_free(&notes);
    sbx_issues_free(&check);
}

static void test_others(const char *text, size_t n)
{
    aptdat_airport d;
    aptdat_options o;
    sbx_issues notes;
    sbx_apt a;
    const sbx_surface *s;
    aptdat_options_init(&o);
    sbx_issues_init(&notes);
    T_CASE("a field where nothing has a name");
    T_EQ_INT(aptdat_parse(airport_text(text, n, "ZZSM"), &d), 0);
    T_EQ_INT(aptdat_convert(&d, &o, &a, &notes), 0);
    T_ASSERT(a.pattern_ft == 1000 && a.nfreq == 1 && a.freq[0].khz == 122800);
    get(&a, SBX_PARKING, "SUD1");
    can_taxi(&a, "SUD1", "A 4");
    can_taxi(&a, "SUD1", "A 22");
    T_ASSERT(has_like(&notes, TN(sweatbox_apt_import_names_made_up, 1)));
    sbx_apt_free(&a);
    aptdat_free(&d);

    T_CASE("runways on water");
    T_EQ_INT(aptdat_parse(airport_text(text, n, "ZZSP"), &d), 0);
    T_EQ_INT(aptdat_convert(&d, &o, &a, &notes), 0);
    s = get(&a, SBX_RUNWAY, "18");
    T_ASSERT(s != NULL && s->width_ft == 2000);
    sbx_apt_free(&a);
    aptdat_free(&d);

    T_CASE("nothing to taxi on");
    T_EQ_INT(aptdat_parse(airport_text(text, n, "ZZHP"), &d), 0);
    T_EQ_INT(aptdat_convert(&d, &o, &a, &notes), -1);
    T_ASSERT(a.ns == 0 && notes.errors > 0);
    aptdat_free(&d);
    sbx_issues_free(&notes);
}

static void test_names(void)
{
    static const char *const taxi[][2] = {
        {"A", "A"}, {"a1", "A1"}, {"TWY A 1", "A1"}, {"Taxiway Bravo", "B"}, {"Alpha 1", "A1"}, {"A-1", "A1"}, {"*", ""},
        {"taxiway", ""}, {"", ""}, {"Link 41", "LINK41"}, {"28/10", "28_10"}, {"AA", "AA"}, {"A B", "AB"},
    };
    static const char *const stand[][2] = {
        {"Gate A12", "A12"}, {"Gate 14B", "14B"}, {"Stand 51R", "51R"}, {"A 12", "A12"}, {"GA Ramp 3", "GA3"},
        {"New Ramp Start 9", "9"}, {"Tie-Down 3", "TD3"}, {"General Aviation (A) - 9", "GA9"}, {"Hangar 1", "HGR1"},
        {"North Apron 5", "N5"}, {"Vorfeld S\xc3\xbc" "d 1", "VORFELD_SUD1"}, {"Gate 14B (Heavy)", "14B"},
    };
    static const char *const order[] = {"A", "A1", "A2", "A2B", "A10", "B", "B1"};
    aptname_set set;
    aptdat_ramp r;
    char out[SBX_NAME_MAX + 1];
    size_t i;
    T_CASE("names of taxiways");
    for (i = 0; i < sizeof taxi / sizeof taxi[0]; i++) {
        aptname_taxiway(taxi[i][0], out);
        T_EQ_STR(out, taxi[i][1]);
    }
    T_CASE("names of stands");
    memset(&r, 0, sizeof r);
    for (i = 0; i < sizeof stand / sizeof stand[0]; i++) {
        memset(r.name, 0, sizeof r.name);
        memcpy(r.name, stand[i][0], strlen(stand[i][0]));
        aptname_stand(&r, out);
        T_EQ_STR(out, stand[i][1]);
        T_ASSERT(sbx_name_ok(SBX_PARKING, out, 1));
    }
    memset(r.name, 'X', sizeof r.name - 1u);
    aptname_stand(&r, out);
    T_ASSERT(strlen(out) <= SBX_NAME_MAX && out[0] == 'X');
    T_CASE("a name once");
    memset(&set, 0, sizeof set);
    T_EQ_INT(aptname_new(&set, "A12", 0, out), 0);
    T_EQ_STR(out, "A12");
    T_ASSERT(aptname_new(&set, "A12", 0, out) == 0 && strcmp(out, "A12") != 0 && aptname_has(&set, out));
    for (i = 0; i < 20000; i++)
        T_ASSERT(aptname_new(&set, "ABCDEFGHIJKLMNOPQRSTUVWXYZ", 1, out) == 0 && strlen(out) <= SBX_NAME_MAX);
    T_ASSERT(aptname_id(&set, "A12") != NULL && *aptname_id(&set, "A12") == -1 && aptname_id(&set, "B") == NULL);
    aptname_free(&set);
    T_CASE("in the order people expect");
    for (i = 0; i + 1u < sizeof order / sizeof order[0]; i++)
        T_ASSERT(aptname_cmp(order[i], order[i + 1u]) < 0 && aptname_cmp(order[i + 1u], order[i]) > 0);
    T_ASSERT(aptname_cmp("A10", "A10") == 0);
}

/* A text that lost pieces, or has them twice: no crash, and what converts is an airport without errors. */
static void test_damaged(slice text)
{
    char *b = malloc(text.n);
    unsigned seed = 12345;
    size_t i, k;
    T_CASE("damaged");
    for (i = 0; b != NULL && i < 400; i++) {
        aptdat_airport d;
        aptdat_options o;
        sbx_issues is;
        sbx_apt a;
        memcpy(b, text.p, text.n);
        for (k = 0; k < 1u + i % 40u; k++) {
            size_t at, from, len;
            seed = seed * 1103515245u + 12345u;
            at = (seed >> 8) % text.n;
            seed = seed * 1103515245u + 12345u;
            from = (seed >> 8) % text.n;
            seed = seed * 1103515245u + 12345u;
            len = (seed >> 8) % 60u;
            for (; len > 0 && at < text.n && from < text.n; len--)
                b[at++] = text.p[from++];
        }
        if (aptdat_parse(slice_make(b, text.n), &d) != 0)
            continue;
        aptdat_options_init(&o);
        sbx_issues_init(&is);
        if (aptdat_convert(&d, &o, &a, NULL) == 0) {
            sbx_apt_check(&a, &is);
            T_EQ_INT(is.errors, 0);
            sbx_apt_free(&a);
        }
        sbx_issues_free(&is);
        aptdat_free(&d);
    }
    free(b);
}

void suite_sbx_aptdat(void)
{
    size_t n;
    char *text = slurp(&n);
    test_names();
    if (n > 0) {
        test_index(text, n);
        test_parse(airport_text(text, n, "ZZMA"));
        test_convert(airport_text(text, n, "ZZMA"));
        test_others(text, n);
        test_damaged(airport_text(text, n, "ZZMA"));
    }
    free(text);
}
