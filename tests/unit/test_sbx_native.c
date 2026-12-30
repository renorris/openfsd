/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* openfsd's own airport and scenario files (src/sweatbox/native.h). */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "sbx_text.h"
#include "suites.h"

#include "core/buf.h"
#include "sweatbox/native.h"
#include "sweatbox/text.h"
#include "sweatbox/sim.h"
#include "text/sweatbox.h"

#define DIR_FIX "tests/fixtures/sweatbox/"

static char *slurp(const char *name, size_t *n)
{
    char path[128];
    FILE *f;
    char *b = malloc(SBX_FILE_MAX + 2u);
    snprintf(path, sizeof path, DIR_FIX "%s", name);
    f = fopen(path, "rb");
    *n = f != NULL && b != NULL ? fread(b, 1, SBX_FILE_MAX + 1u, f) : 0;
    if (f == NULL)
        t_fail(__FILE__, __LINE__, "cannot open %s", path);
    else
        fclose(f);
    return b;
}

static void is_file(const buf *b, const char *name)
{
    size_t n;
    char *f = slurp(name, &n);
    t_checks++;
    if (b->len != n || memcmp(b->p, f, n) != 0)
        t_fail(__FILE__, __LINE__, "%s is not what is written now", name);
    free(f);
}

typedef struct {
    const sbx_air *air;
    int refused, reports;
    char last[400];
} listener;

/* What the simulation says later about a command of the scenario: why it does not obey. */
static void on_say(void *ud, int kind, uint32_t id, uint32_t khz, const char *text)
{
    listener *l = ud;
    size_t i, k;
    (void)id;
    (void)khz;
    l->reports += kind == SBX_SAY_REPORT;
    for (i = 0; kind == SBX_SAY_NOTICE && i < l->air->n; i++) {
        for (k = 0; k < l->air->e[i].ac.ncmd; k++) {
            const char *cmd = l->air->e[i].ac.cmd[k];
            size_t n = strlen(cmd);
            if (strncmp(text, cmd, n) == 0 && text[n] == ':') {
                l->refused++;
                snprintf(l->last, sizeof l->last, "%s", text);
            }
        }
    }
}

/* Load a scenario with its airport and let it run. Returns the commands that
 * were refused; *there: aircraft at the end, EIDEF's and EIABC's state in st. */
static int play(const sbx_apt *a, const sbx_air *air, int seconds, listener *l, size_t *there, int st[2])
{
    static const char *const watched[2] = {"EIDEF", "EIABC"};
    sbx_sim_config cfg;
    sbx_issues is;
    sbx_sim *s;
    char err[200] = "";
    size_t i;
    int t, k;
    memset(l, 0, sizeof *l);
    l->air = air;
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = 7;
    cfg.ud = l;
    cfg.say = on_say;
    st[0] = st[1] = 0;
    s = sbx_sim_new(&cfg);
    T_ASSERT(s != NULL);
    if (s == NULL)
        return -1;
    sbx_issues_init(&is);
    T_EQ_INT(sbx_sim_set_airport(s, a, err, sizeof err), 0);
    T_EQ_STR(err, "");
    T_EQ_INT(sbx_sim_add_scenario(s, air, &is), 6);
    for (i = 0; i < is.n; i++) { /* of those that are there at once */
        if (is.v[i].severity >= SBX_WARN) {
            l->refused++;
            snprintf(l->last, sizeof l->last, "%s", is.v[i].text);
        }
    }
    sbx_sim_set_paused(s, 0);
    for (t = 0; t < seconds * 1000 / (int)SBX_STEP_MS; t++) {
        sbx_sim_step(s);
        for (k = 0; k < 2; k++) {
            const sbx_ac *c = sbx_sim_find(s, watched[k]);
            /* that it left the ground, and was on it again */
            if (c != NULL)
                st[k] = !c->on_ground ? st[k] | 1 : st[k] & 1 ? st[k] | 2 : st[k];
            if (k == 0 && c != NULL && strcmp(c->hold_short, "16") == 0)
                st[k] |= 4;
        }
    }
    *there = sbx_sim_count(s);
    T_EQ_INT(sbx_sim_waiting(s, NULL), 0);
    sbx_issues_free(&is);
    sbx_sim_free(s);
    return l->refused;
}

/* The example files are in the documentation: all in them has to work. */
static void test_example_plays(void)
{
    sbx_apt a;
    sbx_air s;
    sbx_issues is;
    listener l;
    size_t n, there = 0;
    int st[2];
    char *text, want[120];
    T_CASE("the example scenario plays to its end, no command refused");
    sbx_issues_init(&is);
    text = slurp("EIDW.airport.json", &n);
    T_EQ_INT(sbx_airport_read(slice_make(text, n), &a, &is, NULL), 0);
    free(text);
    text = slurp("EIDW.scenario.json", &n);
    T_EQ_INT(sbx_scenario_read(slice_make(text, n), &s, &is, NULL), 0);
    free(text);
    T_EQ_INT(play(&a, &s, 900, &l, &there, st), 0);
    T_EQ_STR(l.last, "");
    T_ASSERT(there >= 5);     /* the arrival may have been taken off */
    T_ASSERT(st[0] == 4);     /* waits at runway 16 */
    T_ASSERT(st[1] == 3);     /* flew, touched down and */
    T_CASE("and its exports");
    sbx_air_free(&s);
    sbx_apt_free(&a);
    text = slurp("EIDW.apt", &n);
    T_EQ_INT(sbx_airport_read(slice_make(text, n), &a, &is, NULL), 0);
    free(text);
    text = slurp("EIDW.air", &n);
    T_EQ_INT(sbx_scenario_read(slice_make(text, n), &s, &is, NULL), 0);
    free(text);
    T_EQ_INT(play(&a, &s, 900, &l, &there, st), 0);
    T_EQ_STR(l.last, "");
    T_CASE("a command that cannot be obeyed is noticed");
    for (n = 0; n < s.n; n++) {
        if (strcmp(s.e[n].ac.callsign, "EIDEF") == 0) {
            sbx_acdef_remove_cmd(&s.e[n].ac, 0);
            T_EQ_INT(sbx_acdef_add_cmd(&s.e[n].ac, "taxi m zz 16"), 0);
        }
    }
    T_EQ_INT(play(&a, &s, 900, &l, &there, st), 1);
    text_snprintf(want, sizeof want, TE(sweatbox_route_no_taxiway), "ZZ");
    T_ASSERT(strstr(l.last, want) != NULL);
    sbx_air_free(&s);
    sbx_apt_free(&a);
    sbx_issues_free(&is);
}

/* The files in the repository: openfsd's are the originals, TWRTrainer's their exports. */
static void test_fixtures(void)
{
    sbx_apt a, b;
    sbx_air s, t;
    sbx_issues is;
    sbx_format f;
    buf out;
    size_t n;
    char *text = slurp("EIDW.airport.json", &n);
    const sbx_surface *q;
    int i;
    T_CASE("the airport file");
    buf_init(&out, SBX_FILE_MAX);
    sbx_issues_init(&is);
    T_EQ_INT(sbx_airport_read(slice_make(text, n), &a, &is, &f), 0);
    T_ASSERT(is.n == 0 && f == SBX_FMT_AIRPORT);
    T_EQ_INT(sbx_airport_write(&a, &out), 0);
    is_file(&out, "EIDW.airport.json");
    T_EQ_STR(a.name, "Dublin");
    T_EQ_STR(a.registration, "EI");
    T_ASSERT(a.magvar == 1.5 && a.nfreq == 3 && a.freq[0].khz == 124530 && a.nring == 2 && a.ring[1].hole);
    i = sbx_apt_find(&a, SBX_PARKING, "200", NULL);
    q = &a.s[i < 0 ? 0 : i];
    T_ASSERT(i >= 0 && q->have_heading && q->heading == 355 && q->size == 'C' && q->use == SBX_USE_AIRLINE);
    T_EQ_STR(q->airlines, "EIN,EAI");
    i = sbx_apt_find(&a, SBX_HOLD, "HB7", NULL);
    q = &a.s[i < 0 ? 0 : i];
    T_ASSERT(i >= 0 && q->hold == SBX_HOLD_RUNWAY);
    T_EQ_STR(q->hold_runway, "28L");
    i = sbx_apt_find(&a, SBX_TAXIWAY, "F", NULL);
    T_ASSERT(i >= 0 && a.s[i].width_ft == 82 && sbx_apt_next_part(&a, i) >= 0);
    sbx_apt_check(&a, &is);
    T_EQ_INT(is.n, 0);
    /* the intersections are there, without being in the file */
    i = sbx_apt_find(&a, SBX_RUNWAY, "16", NULL);
    T_ASSERT(i >= 0 && a.s[i].npt == 6);
    buf_reset(&out);
    T_EQ_INT(sbx_apt_write(&a, &out, &is), 0);
    is_file(&out, "EIDW.apt");
    T_ASSERT(is.errors == 0 && has_text(&is, T(sweatbox_apt_write_taxiway_part), "F", "F1") &&
             has_text(&is, TN(sweatbox_apt_write_left_frequencies, 3), 3));
    sbx_issues_free(&is);
    free(text);

    T_CASE("the scenario file");
    text = slurp("EIDW.scenario.json", &n);
    T_EQ_INT(sbx_scenario_read(slice_make(text, n), &s, &is, &f), 0);
    T_ASSERT(is.n == 0 && f == SBX_FMT_SCENARIO && sbx_air_count(&s) == 6);
    T_EQ_STR(s.title, "Morning departures");
    T_EQ_STR(s.airport, "EIDW");
    T_ASSERT(s.briefing != NULL && strchr(s.briefing, '\n') != NULL);
    buf_reset(&out);
    T_EQ_INT(sbx_scenario_write(&s, &out), 0);
    is_file(&out, "EIDW.scenario.json");
    T_ASSERT(!s.e[1].ac.resolved && s.e[1].ac.engine == 'J' && s.e[1].ac.at == SBX_AT_PARKING);
    T_ASSERT(s.e[5].ac.at == SBX_AT_FINAL && s.e[5].ac.mode == 'N' && s.e[1].ac.mode == 'S');
    T_EQ_INT(sbx_air_write(&s, &out, NULL), -1);
    T_EQ_INT(sbx_air_resolve(&s, &a, &is), 0);
    T_ASSERT(s.e[2].ac.heading == 90 && s.e[1].ac.heading == 356.5);
    sbx_air_check(&s, &a, &is);
    T_EQ_INT(is.n, 0);
    buf_reset(&out);
    T_EQ_INT(sbx_air_write(&s, &out, NULL), 0);
    is_file(&out, "EIDW.air");
    free(text);

    T_CASE("names for places");
    T_EQ_INT(sbx_scenario_read(buf_slice(&out), &t, NULL, &f), 0);
    T_ASSERT(f == SBX_FMT_AIR);
    T_EQ_INT(sbx_scenario_name_places(&t, &a), 4); /* all but the radial and the one on M */
    T_EQ_STR(t.airport, "EIDW");
    for (i = 0; (size_t)i < t.n; i++) {
        const sbx_acdef *d = &t.e[i].ac;
        if (strcmp(d->callsign, "EIN123") == 0)
            T_ASSERT(d->at == SBX_AT_PARKING && strcmp(d->at_name, "200") == 0 && !d->have_heading);
        if (strcmp(d->callsign, "RYR45P") == 0)
            T_ASSERT(d->at == SBX_AT_PARKING && d->have_heading && d->heading == 90);
        if (strcmp(d->callsign, "BAW834") == 0)
            T_ASSERT(d->at == SBX_AT_FINAL && d->at_nm == 8 && !d->have_alt && !d->have_speed &&
                     strcmp(d->at_name, "28L") == 0);
        if (strcmp(d->callsign, "EIDEF") == 0)
            T_ASSERT(d->at == SBX_AT_POSITION);
    }
    sbx_air_free(&t);

    T_CASE("the airport inside of the scenario");
    s.own_airport = malloc(sizeof *s.own_airport);
    T_ASSERT(s.own_airport != NULL && sbx_apt_copy(s.own_airport, &a) == 0);
    buf_reset(&out);
    T_EQ_INT(sbx_scenario_write(&s, &out), 0);
    T_EQ_INT(sbx_scenario_read(buf_slice(&out), &t, &is, NULL), 0);
    T_ASSERT(is.n == 0 && t.own_airport != NULL && sbx_apt_equal(t.own_airport, &a));
    T_EQ_STR(t.airport, "EIDW");
    T_EQ_INT(sbx_apt_copy(&b, &a), 0);
    sbx_apt_free(&b);
    sbx_air_free(&t);
    sbx_air_free(&s);
    sbx_apt_free(&a);
    sbx_issues_free(&is);
    buf_free(&out);
}

/* Every member there is: read, written, and none taken for unknown. The schemas are checked against
 * the same files (tests/contract/schema_check.py), so the three stay in step. */
static void test_every(void)
{
    sbx_apt a;
    sbx_air s;
    sbx_issues is;
    buf out;
    size_t n, i;
    char *text = slurp("every.airport.json", &n);
    T_CASE("every member of the formats");
    buf_init(&out, SBX_FILE_MAX);
    sbx_issues_init(&is);
    T_EQ_INT(sbx_airport_read(slice_make(text, n), &a, &is, NULL), 0);
    T_ASSERT(is.n == 0 && a.extra == NULL && a.ns == 7);
    for (i = 0; i < a.ns; i++)
        T_ASSERT(a.s[i].extra == NULL);
    T_ASSERT(a.s[0].displaced_ft[0] == 300 && a.s[0].displaced_ft[1] == 150 && a.s[0].turnoff == SBX_TURNOFF_LEFT);
    T_EQ_INT(sbx_airport_write(&a, &out), 0);
    is_file(&out, "every.airport.json");
    sbx_apt_free(&a);
    free(text);
    text = slurp("every.scenario.json", &n);
    T_EQ_INT(sbx_scenario_read(slice_make(text, n), &s, &is, NULL), 0);
    T_ASSERT(is.n == 0 && s.extra == NULL && s.n == 8 && s.own_airport != NULL);
    for (i = 0; i < s.n; i++)
        T_ASSERT(s.e[i].ac.extra == NULL);
    buf_reset(&out);
    T_EQ_INT(sbx_scenario_write(&s, &out), 0);
    is_file(&out, "every.scenario.json");
    sbx_air_free(&s);
    free(text);
    buf_free(&out);
}

/* All the airports of it look the same, but nobody has ZZZD. */
static const sbx_apt *layout_of(void *ctx, const char *icao)
{
    const sbx_air *s = ctx;
    return strcmp(icao, "ZZZD") != 0 ? s->more[2].layout : NULL;
}

/* A scenario that spans airports is version 2, which an openfsd that knows one airport refuses; any other is version 1, as ever. */
static void test_several(void)
{
    static const char *const names[] = {"ZZZA", "ZZZB", "ZZZC", "ZZZ9", "ZZZD"};
    char v[SBX_SIM_FIELDS][SBX_NAME_MAX + 1];
    sbx_air s, t;
    sbx_issues is;
    buf out;
    size_t n, i;
    char *text = slurp("several.scenario.json", &n);
    T_CASE("a scenario with several airports");
    buf_init(&out, SBX_FILE_MAX);
    sbx_issues_init(&is);
    T_EQ_INT(sbx_scenario_read(slice_make(text, n), &s, &is, NULL), 0);
    T_ASSERT(is.n == 0 && s.extra == NULL && s.n == 8 && s.own_airport == NULL && s.nmore == 3 && s.ntop == 2);
    T_ASSERT(!s.more[0].alone && s.more[1].alone && s.more[1].ntop == 2 && s.more[1].layout == NULL && s.more[2].alone && s.more[2].layout != NULL);
    T_EQ_INT(sbx_air_airports(&s, v), 5);
    for (i = 0; i < 5; i++)
        T_EQ_STR(v[i], names[i]);
    T_EQ_INT(sbx_scenario_write(&s, &out), 0);
    is_file(&out, "several.scenario.json");
    T_EQ_INT(sbx_air_copy(&t, &s), 0);
    T_ASSERT(sbx_air_equal(&s, &t));
    t.more[2].layout->field_ft += 1.0;
    T_ASSERT(!sbx_air_equal(&s, &t));
    /* what makes it version 2: another airport in the list, or an aircraft at one */
    while (t.nmore > 0)
        sbx_air_more_remove(&t, 0);
    buf_reset(&out);
    T_EQ_INT(sbx_scenario_write(&t, &out), 0);
    buf_putc(&out, '\0');
    T_ASSERT(strstr(out.p, "\"version\": 2") != NULL && strstr(out.p, "\"airports\"") == NULL);
    for (i = 0; i < t.n; i++)
        t.e[i].ac.at_airport[0] = '\0';
    buf_reset(&out);
    T_EQ_INT(sbx_scenario_write(&t, &out), 0);
    buf_putc(&out, '\0');
    T_ASSERT(strstr(out.p, "\"version\": 1") != NULL && strstr(out.p, "\"version\": 2") == NULL);
    sbx_air_free(&t);
    T_CASE("and as an aircraft file it has positions");
    sbx_issues_free(&is);
    T_EQ_INT(sbx_air_resolve(&s, s.more[2].layout, &is), 4); /* the others are not known: it is taken for the scenario's own */
    T_ASSERT(s.e[1].ac.resolved && s.e[2].ac.resolved && !s.e[3].ac.resolved && !s.e[4].ac.resolved && s.e[5].ac.resolved);
    sbx_issues_free(&is);
    s.n -= 2; /* those on a route need navigation data */
    T_EQ_INT(sbx_air_resolve_all(&s, layout_of, &s, &is), 0);
    T_ASSERT(is.n == 0 && s.e[1].ac.resolved && s.e[2].ac.resolved && s.e[3].ac.resolved && s.e[4].ac.resolved && s.e[5].ac.resolved);
    T_ASSERT(sbx_dist_nm(s.e[2].ac.pos, s.more[2].layout->s[1].pt[0]) < 0.001 && s.e[3].ac.alt_ft > 2000.0);
    buf_reset(&out);
    T_EQ_INT(sbx_air_write(&s, &out, &is), 0);
    T_ASSERT(is.n > 0);
    T_EQ_INT(sbx_scenario_read(buf_slice(&out), &t, NULL, NULL), 0);
    T_ASSERT(t.nmore == 0);
    for (i = 0; i < t.n; i++)
        T_ASSERT(!t.e[i].is_ac || (t.e[i].ac.at == SBX_AT_POSITION && t.e[i].ac.at_airport[0] == '\0'));
    sbx_air_free(&t);
    s.n += 2;
    sbx_air_free(&s);
    free(text);
    T_CASE("versions of a scenario");
    sbx_issues_free(&is);
    T_EQ_INT(sbx_scenario_read(slice_cstr("{\"format\": \"openfsd scenario\", \"version\": 3, \"aircraft\": []}"), &s, &is, NULL), -1);
    T_ASSERT(is.errors == 1 && has_text(&is, T(sweatbox_file_format_newer), 3LL, SBX_SCENARIO_VERSION));
    sbx_air_free(&s);
    sbx_issues_free(&is);
    T_EQ_INT(sbx_scenario_read(slice_cstr("{\"format\": \"openfsd scenario\", \"version\": 2, \"aircraft\": []}"), &s, &is, NULL), 0);
    T_ASSERT(is.n == 0);
    sbx_air_free(&s);
    sbx_issues_free(&is);
    buf_free(&out);
}

/* A file without its pavement: for sessions that would be too large. */
static void test_lean(void)
{
    static const struct {
        const char *was, *is;
    } v[] = {
        {"{ \"format\" : \"openfsd airport\",\r\n\t\"pavement\": {\"a, b\": [1, {\"x\": \"}\"}]}, \"icao\": \"ZZZA\" }\n", "{\"format\":\"openfsd airport\",\"icao\":\"ZZZA\"}"},
        {"{\"pavement\": {}, \"format\": \"openfsd airport\", \"icao\": \"ZZZA\"}", "{\"format\":\"openfsd airport\",\"icao\":\"ZZZA\"}"},
        {"{\"format\": \"openfsd airport\", \"name\": \"The \\\"pavement\\\": \\\\\", \"pavement\": [ ] }", "{\"format\":\"openfsd airport\",\"name\":\"The \\\"pavement\\\": \\\\\"}"},
        {"{\"format\": \"openfsd airport\", \"name\": \"pavement\", \"x\": {\"pavement\": [1, 2]}}", NULL},
        {"[AIRPORT]\nicao=ZZZA\n", NULL},
    };
    static const char *const files[] = {"EIDW.airport.json", "every.airport.json", "../../../docs/examples/sweatbox/EIDW.airport.json"};
    buf out, x, y;
    size_t i;
    T_CASE("an airport without its pavement");
    buf_init(&out, SBX_FILE_MAX);
    buf_init(&x, SBX_FILE_MAX);
    buf_init(&y, SBX_FILE_MAX);
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        buf_reset(&out);
        T_EQ_INT(sbx_airport_lean(slice_cstr(v[i].was), &out), v[i].is != NULL);
        T_ASSERT(slice_eq_cstr(buf_slice(&out), v[i].is != NULL ? v[i].is : ""));
    }
    for (i = 0; i < sizeof files / sizeof files[0]; i++) {
        size_t n, rings;
        char *text = slurp(files[i], &n);
        sbx_apt a, b;
        buf_reset(&out);
        buf_reset(&x);
        buf_reset(&y);
        T_EQ_INT(sbx_airport_lean(slice_make(text, n), &out), 1);
        T_EQ_INT(sbx_airport_read(slice_make(text, n), &a, NULL, NULL), 0);
        T_EQ_INT(sbx_airport_read(buf_slice(&out), &b, NULL, NULL), 0);
        T_ASSERT(a.nring > 0 && b.nring == 0);
        rings = a.nring;
        a.nring = 0;
        T_ASSERT(sbx_airport_write(&a, &x) == 0 && sbx_airport_write(&b, &y) == 0 && slice_eq(buf_slice(&x), buf_slice(&y)));
        a.nring = rings;
        sbx_apt_free(&a);
        sbx_apt_free(&b);
        free(text);
    }
    buf_free(&out);
    buf_init(&out, 20);
    T_EQ_INT(sbx_airport_lean(slice_cstr(v[0].was), &out), -1);
    buf_free(&out);
    buf_free(&x);
    buf_free(&y);
}

static void test_format_of(void)
{
    static const struct {
        const char *text;
        sbx_format want;
    } t[] = {
        {"", SBX_FMT_UNKNOWN}, {"hello", SBX_FMT_UNKNOWN}, {"{}", SBX_FMT_UNKNOWN}, {"[1]", SBX_FMT_UNKNOWN},
        {"\xEF\xBB\xBF \r\n{\"version\": 1, \"format\": \"openfsd airport\"}", SBX_FMT_AIRPORT},
        {"{\"x\": {\"format\": \"openfsd airport\"}, \"format\" : \"openfsd scenario\", broken", SBX_FMT_SCENARIO},
        {"{\"x\": \"format\", \"y\": \"openfsd scenario\"}", SBX_FMT_UNKNOWN},
        {"{\"a\\\"format\": \"openfsd airport\"", SBX_FMT_UNKNOWN},
        {"{\"format", SBX_FMT_UNKNOWN}, {"{\"format\\", SBX_FMT_UNKNOWN},
        {"; notes\n\nicao=EIDW", SBX_FMT_APT}, {"[Taxiway A]\n", SBX_FMT_APT}, {" Magnetic variation = 3\r\n", SBX_FMT_APT},
        {"; x\nA1:C172:P:V::::::1200:S:1:1:0:0:1", SBX_FMT_AIR}, {"A1:C172:P:V", SBX_FMT_UNKNOWN},
    };
    size_t i;
    sbx_air a;
    sbx_apt p;
    sbx_issues is;
    sbx_format f;
    T_CASE("formats are told apart by content");
    for (i = 0; i < sizeof t / sizeof t[0]; i++)
        if (sbx_format_of(slice_cstr(t[i].text)) != t[i].want)
            t_fail(__FILE__, __LINE__, "%s: %d", t[i].text, (int)sbx_format_of(slice_cstr(t[i].text)));
    T_EQ_INT(sbx_scenario_read(slice_cstr("; nothing yet\n"), &a, NULL, &f), 0);
    T_ASSERT(a.n == 1 && f == SBX_FMT_AIR);
    sbx_air_free(&a);
    sbx_issues_init(&is);
    T_EQ_INT(sbx_scenario_read(slice_cstr("icao=EIDW\n"), &a, &is, NULL), -1);
    T_ASSERT(has_text(&is, T(sweatbox_file_format_is_airport)));
    T_EQ_INT(sbx_airport_read(slice_cstr("{\"format\": \"openfsd scenario\"}"), &p, &is, NULL), -1);
    T_ASSERT(has_text(&is, T(sweatbox_file_format_is_scenario)));
    T_EQ_INT(sbx_airport_read(slice_cstr("{\"format\": \"x\"}"), &p, &is, NULL), -1);
    T_ASSERT(has_text(&is, T(sweatbox_file_format_not_airport), "openfsd airport"));
    T_ASSERT(p.ns == 0);
    sbx_issues_free(&is);
}

/* The issues of an airport, or of a scenario, with `members` in it. */
static void read_members(const char *members, int scenario, sbx_issues *is, buf *again)
{
    buf b;
    buf_init(&b, SBX_FILE_MAX);
    buf_puts(&b, scenario ? "{\"format\": \"openfsd scenario\", \"version\": 1,\n" :
                            "{\"format\": \"openfsd airport\", \"version\": 1, \"icao\": \"EIDW\", \"elevation\": 242,\n");
    buf_puts(&b, members);
    buf_puts(&b, "}");
    sbx_issues_init(is);
    if (scenario) {
        sbx_air a;
        T_EQ_INT(sbx_scenario_read(buf_slice(&b), &a, is, NULL), 0);
        if (again != NULL)
            T_EQ_INT(sbx_scenario_write(&a, again), 0);
        sbx_air_free(&a);
    } else {
        sbx_apt a;
        T_EQ_INT(sbx_airport_read(buf_slice(&b), &a, is, NULL), 0);
        if (again != NULL)
            T_EQ_INT(sbx_airport_write(&a, again), 0);
        sbx_apt_free(&a);
    }
    if (again != NULL)
        buf_putc(again, '\0');
    buf_free(&b);
}

/* What it says about something that is wrong, behind the place ("airport", NULL: nothing), and in which line. */
static void wrong(int scenario, int line, const char *members, const char *place, const char *fmt, ...) TEXT_PRINTF(5, 6);
static void wrong(int scenario, int line, const char *members, const char *place, const char *fmt, ...)
{
    char want[600], all[700];
    sbx_issues is;
    size_t k;
    int found = 0;
    va_list ap;
    va_start(ap, fmt);
    text_vsnprintf(want, sizeof want, fmt, ap);
    va_end(ap);
    if (place != NULL)
        text_snprintf(all, sizeof all, T(sweatbox_file_json_at_place), place, want);
    else
        snprintf(all, sizeof all, "%s", want);
    read_members(members, scenario, &is, NULL);
    for (k = 0; k < is.n; k++)
        if (strcmp(is.v[k].text, all) == 0)
            found = is.v[k].line;
    t_checks++;
    if (found != line)
        t_fail(__FILE__, __LINE__, "%s: line %d, \"%s\", not \"%s\"", members, found, is.n ? is.v[0].text : "no issue", all);
    sbx_issues_free(&is);
}

static void test_wrong(void)
{
    const char *airport = T(sweatbox_file_place_airport), *runway = T(sweatbox_file_place_runway);
    const char *aircraft = T(sweatbox_file_place_aircraft);
    char runway9[64], taxiway[64], stand[64], ein1[64];
    T_CASE("what is wrong is said, with its line");
    text_snprintf(runway9, sizeof runway9, T(sweatbox_file_place_runway_named), "9");
    text_snprintf(taxiway, sizeof taxiway, T(sweatbox_file_place_taxiway_named), "A");
    text_snprintf(ein1, sizeof ein1, T(sweatbox_file_place_aircraft_named), "EIN1");
    wrong(0, 2, "\"variation\": -2.4", airport, T(sweatbox_file_airport_variation));
    wrong(0, 2, "\"variation\": \"2.4\"", airport, T(sweatbox_file_airport_variation));
    wrong(0, 3, "\"name\": \"x\",\n\"name\": \"y\"", airport, T(sweatbox_file_json_twice), "name");
    wrong(0, 2, "\"pattern\": {\"altitude\": \"1200\"}",
          airport, T(sweatbox_file_airport_pattern_altitude), "-2000", "60000");
    wrong(0, 2, "\"pattern\": {\"altitude\": 1e999}", airport, T(sweatbox_file_airport_pattern_altitude), "-2000", "60000");
    wrong(0, 2, "\"pattern\": 5", airport, T(sweatbox_file_json_object), "pattern");
    wrong(0, 2, "\"callsigns\": {\"jets\": [\"EIN\", \"X\", 5]}",
          airport, TN(sweatbox_file_airport_airlines, 2), "jets", 2, (int)sizeof ((sbx_apt *)0)->jets / 4);
    wrong(0, 2, "\"runways\": {}", NULL, T(sweatbox_file_airport_list_of), "runways");
    wrong(0, 2, "\"runways\": [5]", NULL, T(sweatbox_file_airport_runway_object));
    wrong(0, 2, "\"runways\": [{\"ends\": [1]}]", runway, T(sweatbox_file_airport_ends));
    wrong(0, 2, "\"runways\": [{\"ends\": [{\"name\": \"9\"}, {\"name\": \"27\"}]}]",
          runway9, T(sweatbox_file_airport_no_at));
    wrong(0, 2, "\"taxiways\": [{\"name\": \"A\"}]", taxiway, T(sweatbox_file_airport_no_lines));
    wrong(0, 2, "\"taxiways\": [{\"name\": \"A\", \"lines\": [[[53, -6]]]}]", taxiway, T(sweatbox_file_airport_line_short));
    wrong(0, 2, "\"taxiways\": [{\"name\": \"A\", \"lines\": [[[53, -6], [53, -190], [53.001, -6]]]}]",
          taxiway, T(sweatbox_file_airport_point));
    wrong(0, 2, "\"taxiways\": [{\"lines\": []}]", T(sweatbox_file_place_taxiway), T(sweatbox_file_airport_no_name));
    text_snprintf(stand, sizeof stand, T(sweatbox_file_place_stand_named), "2");
    wrong(0, 4, "\"stands\": [\n{\"name\": \"1\", \"at\": [53, -6]},\n{\"name\": \"2\", \"at\": [53]}]",
          stand, T(sweatbox_file_json_point), "at");
    text_snprintf(stand, sizeof stand, T(sweatbox_file_place_stand_named), "1");
    wrong(0, 2, "\"stands\": [{\"name\": \"1\", \"at\": [53, -6], \"use\": \"tea\"}]",
          stand, T(sweatbox_file_json_one_of), "use", "\"airline\", \"cargo\", \"general aviation\", \"military\"", "helicopter");
    wrong(0, 2, "\"stands\": [{\"name\": \"a name that is too long\", \"at\": [53, -6]}]",
          T(sweatbox_file_place_stand), T(sweatbox_file_airport_name_length), (int)SBX_NAME_MAX);
    wrong(0, 2, "\"frequencies\": [{\"name\": \"x\"}]", T(sweatbox_file_place_frequencies), T(sweatbox_file_airport_mhz));
    wrong(0, 2, "\"pavement\": [{\"outline\": [[53, -6], [53, -6.1]]}]",
          T(sweatbox_file_place_pavement), T(sweatbox_file_airport_outline_short));
    wrong(0, 2, "\"notes\": 5", airport, T(sweatbox_file_json_lines), "notes");
    wrong(0, 2, "\"notes\": \"\\ud800\"", airport, T(sweatbox_file_json_lines), "notes");
    wrong(1, 2, "\"aircraft\": [{\"type\": \"A320\"}]", aircraft, T(sweatbox_file_scenario_no_callsign));
    wrong(1, 2, "\"aircraft\": [{\"callsign\": \"EIN 1\", \"at\": {\"stand\": \"1\"}}]",
          aircraft, T(sweatbox_file_scenario_callsign), SBX_CALLSIGN_MAX);
    wrong(1, 2, "\"aircraft\": [{\"callsign\": \"EIN1\", \"type\": \"A320\"}]", ein1, T(sweatbox_file_scenario_no_at));
    wrong(1, 2, "\"aircraft\": [{\"callsign\": \"EIN1\", \"type\": \"A320\", \"at\": {\"stand\": \"1\", \"final\": \"9\"}}]",
          ein1, T(sweatbox_file_scenario_at_one));
    wrong(1, 2, "\"aircraft\": [{\"callsign\": \"EIN1\", \"type\": \"A320\", \"at\": {\"final\": \"9\"}}]",
          ein1, T(sweatbox_file_scenario_no_distance));
    wrong(1, 2, "\"aircraft\": [{\"callsign\": \"EIN1\", \"type\": \"A320\", \"at\": {\"stand\": \"1\", \"speed\": 5}}]",
          ein1, T(sweatbox_file_scenario_at_goes_with), "speed", "stand");
    wrong(1, 2, "\"aircraft\": [{\"callsign\": \"EIN1\", \"type\": \"A320\", \"at\": {\"final\": \"9\", \"distance\": 5, \"heading\": 5}}]",
          ein1, T(sweatbox_file_scenario_at_goes_with), "heading", "final");
    wrong(1, 2, "\"aircraft\": [{\"callsign\": \"EIN1\", \"type\": \"XYZ9\", \"at\": {\"stand\": \"1\"}}]",
          ein1, T(sweatbox_file_scenario_no_engine));
    wrong(1, 3, "\"aircraft\": [{\"callsign\": \"EIN1\", \"type\": \"A320\", \"at\": {\"stand\": \"1\"},\n\"squawk\": 2000}]",
          ein1, T(sweatbox_file_scenario_squawk));
}

static void test_refused(void)
{
    sbx_apt a;
    sbx_issues is;
    char *deep;
    size_t i;
    buf out;
    T_CASE("refused");
    sbx_issues_init(&is);
    T_EQ_INT(sbx_airport_read(slice_cstr("{\"format\": \"openfsd airport\", \"version\": 2}"), &a, &is, NULL), -1);
    T_ASSERT(is.errors == 1 && has_text(&is, T(sweatbox_file_format_newer), 2LL, SBX_NATIVE_VERSION) && a.ns == 0);
    sbx_issues_free(&is);
    T_EQ_INT(sbx_airport_read(slice_cstr("{\"format\": \"openfsd airport\", \"version\": 1,\n\"icao\" \"EIDW\"}"), &a, &is, NULL),
             -1);
    T_ASSERT(is.errors == 1 && is.v[0].line == 2 && has_text(&is, T(sweatbox_file_json_invalid), 2));
    sbx_issues_free(&is);
    /* nested deeper than anything of ours */
    deep = malloc(200001);
    if (deep != NULL) {
        buf_init(&out, SBX_FILE_MAX);
        buf_puts(&out, "{\"format\": \"openfsd airport\", \"x\": ");
        for (i = 0; i < 100000; i++)
            deep[i] = '[';
        buf_put(&out, deep, 100000);
        T_EQ_INT(sbx_airport_read(buf_slice(&out), &a, &is, NULL), -1);
        sbx_issues_free(&is);
        buf_free(&out);
        free(deep);
    }
    T_EQ_INT(sbx_airport_read(slice_make("{\"format\": \"openfsd airport\"\0}", 30), &a, NULL, NULL), -1);
}

/* Members this version does not know come back, where they were. */
static void test_unknown(void)
{
    static const char airport[] =
        "\"new\": {\"a\": [1, 2, {\"b\": null}], \"c\": \"\\u00e9\\n\"}, \"pattern\": {\"shape\": \"oval\", \"size\": 2},"
        "\"runways\": [{\"ends\": [{\"name\": \"9\", \"at\": [53.42, -6.29], \"papi\": \"left\"}, {\"name\": \"27\", \"at\": [53.42, "
        "-6.25], \"papi\": \"right\"}], \"surface\": \"asphalt\"}],"
        "\"taxiways\": [{\"name\": \"A\", \"lines\": [[[53.42, -6.29], [53.43, -6.29]]], \"lights\": true}],"
        "\"stands\": [{\"name\": \"1\", \"at\": [53.421, -6.28], \"jetway\": 2.50}]";
    static const char scenario[] =
        "\"weather\": {\"wind\": \"28010KT\"}, \"aircraft\": [{\"callsign\": \"EIN1\", \"type\": \"A320\", \"mood\": \"good\","
        "\"at\": {\"stand\": \"1\", \"pushed\": true}, \"plan\": {\"alternate\": \"EINN\"}}]";
    static const char *const kept[] = {
        "\"new\": {\"a\": [1, 2, {\"b\": null}], \"c\": \"\\u00e9\\n\"}", "\"shape\": \"oval\"",
        "\"name\": \"9\", \"at\": [53.42, -6.29], \"papi\": \"left\"", "\"papi\": \"right\"", "\"surface\": \"asphalt\"",
        "\"lights\": true", "\"jetway\": 2.50"};
    static const char *const kept2[] = {"\"weather\": {\"wind\": \"28010KT\"}", "\"mood\": \"good\"",
        "\"at\": {\"stand\": \"1\", \"pushed\": true}", "\"alternate\": \"EINN\""};
    sbx_issues is;
    buf out, two;
    size_t i;
    sbx_apt a;
    T_CASE("unknown members are kept");
    buf_init(&out, SBX_FILE_MAX);
    buf_init(&two, SBX_FILE_MAX);
    read_members(airport, 0, &is, &out);
    T_EQ_INT(is.n, 0);
    for (i = 0; i < sizeof kept / sizeof kept[0]; i++)
        if (strstr(out.p, kept[i]) == NULL)
            t_fail(__FILE__, __LINE__, "%s is not in\n%s", kept[i], out.p);
    T_EQ_INT(sbx_airport_read(slice_make(out.p, out.len - 1u), &a, &is, NULL), 0);
    T_EQ_INT(sbx_airport_write(&a, &two), 0);
    T_ASSERT(two.len == out.len - 1u && memcmp(two.p, out.p, two.len) == 0);
    /* those of a runway's end go with it, whatever it is called now */
    sbx_surface_reverse(&a.s[0]);
    memcpy(a.s[0].name, "28", 3);
    buf_reset(&two);
    T_EQ_INT(sbx_airport_write(&a, &two), 0);
    buf_putc(&two, '\0');
    T_ASSERT(strstr(two.p, "\"name\": \"28\", \"at\": [53.42, -6.25], \"papi\": \"right\"") != NULL);
    T_ASSERT(strstr(two.p, "\"name\": \"9\", \"at\": [53.42, -6.29], \"papi\": \"left\"") != NULL);
    T_ASSERT(strstr(two.p, "\"surface\": \"asphalt\"") != NULL);
    buf_reset(&two);
    T_EQ_INT(sbx_apt_write(&a, &two, &is), 0);
    T_ASSERT(has_like(&is, TN(sweatbox_file_unknown_left_out, 2)));
    sbx_apt_free(&a);
    sbx_issues_free(&is);
    buf_reset(&out);
    read_members(scenario, 1, &is, &out);
    T_EQ_INT(is.n, 0);
    for (i = 0; i < sizeof kept2 / sizeof kept2[0]; i++)
        if (strstr(out.p, kept2[i]) == NULL)
            t_fail(__FILE__, __LINE__, "%s is not in\n%s", kept2[i], out.p);
    sbx_issues_free(&is);
    /* also of an end whose name is no runway's */
    buf_reset(&out);
    read_members("\"runways\": [{\"ends\": [{\"name\": \"t-1\", \"at\": [53.42, -6.29], \"papi\": \"left\"},"
                 "{\"name\": \"19\", \"at\": [53.42, -6.25]}]}]", 0, &is, &out);
    T_ASSERT(strstr(out.p, "\"papi\": \"left\"") != NULL);
    sbx_issues_free(&is);
    buf_free(&out);
    buf_free(&two);
}

/* Defaults, and text of every kind. */
static void test_details(void)
{
    sbx_apt a, b;
    sbx_air s, t;
    sbx_issues is;
    buf out;
    char *big;
    size_t i;
    T_CASE("defaults");
    T_EQ_INT(sbx_airport_read(slice_cstr("{\"format\": \"openfsd airport\", \"version\": 1, \"icao\": \"eidw\", \"elevation\": 242,"
        "\"runways\": [{\"ends\": [{\"name\": \"09\", \"at\": [53.42, -6.29]}, {\"name\": \"27\", \"at\": [53.42, -6.25], "
        "\"exit\": \"left\"}]}]}"), &a, NULL, NULL), 0);
    T_ASSERT(a.magvar == 1.5 && a.pattern_ft == 1242 && a.pattern_nm == 1); /* the magnetic model's */
    T_EQ_STR(a.icao, "EIDW");
    T_EQ_STR(a.s[0].name, "9");
    T_EQ_INT(a.s[0].turnoff, SBX_TURNOFF_RIGHT); /* of the first end */
    T_CASE("text");
    memcpy(a.name, "M\xC3\xBCnchen \"X\"\\", 14);
    a.name[13] = '\0';
    a.lead = malloc(64);
    if (a.lead != NULL)
        snprintf(a.lead, 64, "one\n\n\ttwo \xE2\x82\xAC\n");
    memcpy(a.credits.authors, "\xC3\x85sa", 5);
    a.magvar = -13.15;
    a.jets[0] = '\0';
    a.registration[0] = '\0';
    buf_init(&out, SBX_FILE_MAX);
    T_EQ_INT(sbx_airport_write(&a, &out), 0);
    T_EQ_INT(sbx_airport_read(buf_slice(&out), &b, NULL, NULL), 0);
    T_ASSERT(sbx_apt_equal(&a, &b));
    T_EQ_STR(b.jets, "");
    T_EQ_STR(b.lead, "one\n\n\ttwo \xE2\x82\xAC\n");
    T_ASSERT(b.magvar == -13.15);
    T_ASSERT(strcmp(b.credits.authors, "\xC3\x85sa") == 0 && b.credits.source[0] == '\0');
    sbx_apt_free(&b);
    buf_reset(&out);
    T_EQ_INT(sbx_airport_read(slice_cstr("{\"format\": \"openfsd airport\", \"version\": 1, \"icao\": \"EIDW\", \"credits\": "
        "{\"license\": \"GPL 2.0\", \"year\": 2026}}"), &b, NULL, NULL), 0);
    T_EQ_STR(b.credits.license, "GPL 2.0");
    T_EQ_INT(sbx_airport_write(&b, &out), 0);
    buf_putc(&out, '\0');
    T_ASSERT(strstr((const char *)out.p, "\"year\": 2026") != NULL); /* what this version does not know is kept */
    sbx_apt_free(&b);
    /* what cannot be seen is not part of a text, least of all at its ends */
    T_EQ_INT(sbx_airport_read(slice_cstr("{\"format\": \"openfsd airport\", \"version\": 1, \"icao\": \"EIDW\","
                                         "\"name\": \"\\u0001 a\\tb \\u007f\\n\"}"), &b, NULL, NULL), 0);
    T_EQ_STR(b.name, "a b");
    sbx_apt_free(&b);
    /* a taxiway not drawn yet is not written; duplicates are, for whoever made them to see */
    T_ASSERT(sbx_apt_add(&a, SBX_TAXIWAY, "Z", "") != NULL);
    for (i = 0; i < 2; i++) {
        sbx_pt p = {53.421, -6.28};
        sbx_surface *q = sbx_apt_add(&a, SBX_PARKING, "1", "");
        T_ASSERT(q != NULL && sbx_surface_insert(q, 0, p) == 0);
    }
    buf_reset(&out);
    T_EQ_INT(sbx_airport_write(&a, &out), 0);
    T_EQ_INT(sbx_airport_read(buf_slice(&out), &b, NULL, NULL), 0);
    T_ASSERT(b.ns == 3 && b.s[2].kind == SBX_PARKING);
    sbx_apt_free(&b);
    sbx_apt_free(&a);

    T_CASE("what says nothing is not written");
    T_EQ_INT(sbx_airport_read(slice_cstr("{\"format\": \"openfsd airport\", \"version\": 1, \"icao\": \"EIDW\", \"elevation\": 242,"
        "\"runways\": [{\"ends\": [{\"name\": \"9\", \"at\": [53.42, -6.29], \"displaced\": 0}, {\"name\": \"27\", \"at\": [53.42, "
        "-6.25], \"displaced\": 0}]}], \"holds\": [{\"name\": \"H1\", \"at\": [53.421, -6.28], \"runway\": \"27\", \"kind\": \"runway\"},"
        "{\"name\": \"H2\", \"at\": [53.422, -6.28], \"runway\": \"27\"}, {\"name\": \"H3\", \"at\": [53.423, -6.28], \"runway\": \"27\", "
        "\"kind\": \"ils\"}, {\"name\": \"H4\", \"at\": [53.424, -6.28], \"kind\": \"runway\"}, {\"name\": \"H5\", \"at\": [53.425, -6.28]}],"
        "\"notes\": \"\"}"), &a, NULL, NULL), 0);
    T_ASSERT(!a.s[0].have_displaced && a.s[1].hold == SBX_HOLD_RUNWAY && a.s[2].hold == SBX_HOLD_RUNWAY && a.s[5].hold == 0);
    buf_reset(&out);
    T_EQ_INT(sbx_airport_write(&a, &out), 0);
    buf_putc(&out, '\0');
    T_ASSERT(strstr(out.p, "displaced") == NULL && strstr(out.p, "\"notes\"") == NULL);
    T_ASSERT(strstr(out.p, "{\"name\": \"H1\", \"at\": [53.421, -6.28], \"runway\": \"27\"},\n") != NULL);
    T_ASSERT(strstr(out.p, "{\"name\": \"H3\", \"at\": [53.423, -6.28], \"runway\": \"27\", \"kind\": \"ils\"},\n") != NULL);
    T_ASSERT(strstr(out.p, "{\"name\": \"H4\", \"at\": [53.424, -6.28], \"kind\": \"runway\"},\n") != NULL);
    sbx_apt_free(&a);
    T_EQ_INT(sbx_scenario_read(slice_cstr("{\"format\": \"openfsd scenario\", \"version\": 1, \"aircraft\": [{\"notes\": \"\"}, "
        "{\"notes\": [\"\", \" \"]}, {\"notes\": \"x\"}]}"), &s, NULL, NULL), 0);
    T_ASSERT(s.n == 1);
    sbx_air_free(&s);
    T_EQ_INT(sbx_air_read(slice_cstr("\n\n; one\n\n;\n\n; two\n; three\n\n\nBAD\n\n"), &s, NULL), 0);
    T_ASSERT(s.n == 3);
    T_EQ_STR(s.e[1].text, "two\nthree");
    T_EQ_INT(sbx_air_insert_text(&s, 1, ""), 0); /* someone is about to write a heading */
    buf_reset(&out);
    T_EQ_INT(sbx_air_write(&s, &out, NULL), 0);
    buf_putc(&out, '\0');
    T_EQ_STR(out.p, "; one\r\n\r\n; two\r\n; three\r\n\r\n; BAD\r\n");
    sbx_air_free(&s);
    sbx_air_init(&s);
    T_EQ_INT(sbx_air_insert_text(&s, 0, " "), 0); /* nothing but that: no list, as when it is read again */
    buf_reset(&out);
    T_EQ_INT(sbx_scenario_write(&s, &out), 0);
    buf_putc(&out, '\0');
    T_ASSERT(strstr(out.p, "aircraft") == NULL);
    sbx_air_free(&s);

    T_CASE("one record, one line");
    T_EQ_INT(sbx_airport_read(slice_cstr("{\"format\": \"openfsd airport\", \"version\": 1, \"icao\": \"EIDW\", \"elevation\": 242,"
        "\"stands\": [{\"name\": \"C1\", \"at\": [53.42993, -6.27236], \"heading\": 175, \"size\": \"E\", \"use\": \"cargo\", "
        "\"airlines\": [\"FDX\", \"UPS\", \"BCS\", \"DHK\", \"ABX\"]}, {\"name\": \"C2\", \"at\": [53.42993, -6.27326], \"heading\": 175, "
        "\"size\": \"E\", \"use\": \"cargo\", \"airlines\": [\"FDX\", \"UPS\", \"BCS\", \"DHK\", \"ABX\", \"GTI\", \"CLX\", \"BOX\"]}]}"),
        &a, NULL, NULL), 0);
    buf_reset(&out);
    T_EQ_INT(sbx_airport_write(&a, &out), 0);
    buf_putc(&out, '\0');
    T_ASSERT(strstr(out.p, "    {\"name\": \"C1\", \"at\": [53.42993, -6.27236], \"heading\": 175, \"size\": \"E\", \"use\": \"cargo\", "
                           "\"airlines\": [\"FDX\", \"UPS\", \"BCS\", \"DHK\", \"ABX\"]},\n") != NULL);
    T_ASSERT(strstr(out.p, "    {\n      \"name\": \"C2\",\n") != NULL);
    sbx_apt_free(&a);

    T_CASE("a position without the rest");
    sbx_issues_init(&is);
    T_EQ_INT(sbx_scenario_read(slice_cstr("{\"format\": \"openfsd scenario\", \"version\": 1, \"aircraft\": ["
        "{\"callsign\": \"ein1\", \"type\": \"xyz9\", \"engine\": \"jet\", \"at\": {\"position\": [53.42, -6.27]}},"
        "{\"callsign\": \"EIN2\", \"type\": \"A320\", \"engine\": \"turboprop\", \"at\": {\"radial\": 0, \"distance\": 5}, "
        "\"transponder\": \"standby\", \"do\": [\"sg\", \" \", \"tg\"]}]}"), &s, &is, NULL), 0);
    T_ASSERT(is.n == 0 && s.n == 2 && !s.e[0].ac.resolved && s.e[0].ac.mode == 'S' && s.e[0].ac.engine == 'J');
    T_ASSERT(s.e[1].ac.at_bearing == 360 && s.e[1].ac.engine == 'T' && s.e[1].ac.mode == 'S' && s.e[1].ac.ncmd == 2);
    T_EQ_STR(s.e[0].ac.callsign, "EIN1");
    buf_reset(&out);
    T_EQ_INT(sbx_scenario_write(&s, &out), 0);
    T_EQ_INT(sbx_scenario_read(buf_slice(&out), &t, &is, NULL), 0);
    T_ASSERT(is.n == 0 && sbx_air_equal(&s, &t));
    sbx_air_free(&t);

    T_CASE("too large to write");
    big = malloc(SBX_FILE_MAX + 1u);
    if (big != NULL) {
        memset(big, 'x', SBX_FILE_MAX);
        big[SBX_FILE_MAX] = '\0';
        free(s.briefing);
        s.briefing = big;
        out.len = 5;
        T_EQ_INT(sbx_scenario_write(&s, &out), SBX_TOO_LARGE);
        T_EQ_INT(out.len, 5);
    }
    sbx_air_free(&s);
    sbx_issues_free(&is);
    buf_free(&out);
}

/* What does not fit in the usual layout, and what does not fit in a file at all. */
static void test_large(void)
{
    static const char *const plan = "\"plan\": {\"rules\": \"IFR\", \"from\": \"EIDW\", \"to\": \"EGLL\", \"altitude\": 24000, "
                                    "\"route\": \"NUGRA1A NUGRA L10 HON UL9 STRUMBLE UN14 VAPID M17 VATRY\", \"remarks\": \"/V/ student one\"}";
    int round;
    T_CASE("one record to a line when it is large");
    for (round = 0; round < 3; round++) {
        /* 2: more than a file can hold, as a copy of unsaved work may be */
        const int n = round == 0 ? 2000 : 3990, times = round == 2 ? 6 : 1;
        buf b, out, again;
        sbx_air a, c;
        sbx_issues is;
        size_t k, lines = 0, longest = 0, from = 0;
        int i, j;
        sbx_issues_init(&is);
        buf_init(&b, SBX_COPY_MAX);
        buf_init(&out, SBX_FILE_MAX);
        buf_puts(&b, "{\"format\": \"openfsd scenario\", \"version\": 1, \"title\": \"Many, so: many\", \"airport\": {\"format\": "
                     "\"openfsd airport\", \"version\": 1, \"icao\": \"EIDW\", \"elevation\": 242, \"taxiways\": [{\"name\": \"A\", "
                     "\"lines\": [[[53.42, -6.27], [53.43, -6.28]], [[53.44, -6.27], [53.45, -6.28]]]}], \"stands\": [{\"name\": "
                     "\"1\", \"at\": [53.42, -6.27]}, {\"name\": \"2\", \"at\": [53.421, -6.27]}]}, \"aircraft\": [");
        for (i = 0; i < n; i++) {
            char z[64];
            snprintf(z, sizeof z, "%s{\"callsign\": \"EIN%04d\", \"type\": \"A320\", ", i ? ", " : "", i);
            buf_puts(&b, z);
            snprintf(z, sizeof z, "\"at\": {\"stand\": \"%d\"}, ", i % 2 + 1);
            buf_puts(&b, z);
            buf_puts(&b, plan);
            for (j = 1; j < times; j++) { /* longer than a file by what it does not know */
                snprintf(z, sizeof z, ", \"x%d\": \"", j);
                buf_puts(&b, z);
                buf_puts(&b, "one, two: three and more of that, up to a hundred characters or so, so that it all gets larger, and so on");
                buf_putc(&b, '"');
            }
            buf_putc(&b, '}');
        }
        buf_puts(&b, "]}");
        T_ASSERT(!b.err && (round != 2 || b.len > 2u * SBX_FILE_MAX));
        T_EQ_INT(sbx_scenario_read(buf_slice(&b), &a, &is, NULL), 0);
        T_EQ_INT(is.n, 0);
        if (round == 2) {
            T_EQ_INT(sbx_scenario_write(&a, &out), SBX_TOO_LARGE);
            T_ASSERT(out.len == 0 && out.err);
            buf_free(&out);
            buf_init(&out, SBX_COPY_MAX);
        }
        T_EQ_INT(sbx_scenario_write(&a, &out), 0);
        T_ASSERT(out.len > 0 && out.len <= out.limit);
        for (k = 0; k < out.len; k++) {
            if (out.p[k] == '\n') {
                longest = k - from > longest ? k - from : longest;
                from = k + 1u;
                lines++;
            }
        }
        if (round == 0)
            T_ASSERT(lines > 3u * (size_t)n && memcmp(out.p, "{\n  \"format\": ", 14) == 0);
        else
        T_ASSERT(lines > (size_t)n + 10u && lines < (size_t)n + 40u && longest < 1000u);
        T_EQ_INT(sbx_scenario_read(buf_slice(&out), &c, &is, NULL), 0);
        T_ASSERT(is.n == 0 && sbx_air_equal(&a, &c));
        buf_init(&again, out.limit);
        T_EQ_INT(sbx_scenario_write(&c, &again), 0);
        T_ASSERT(again.len == out.len && memcmp(again.p, out.p, out.len) == 0);
        sbx_air_free(&a);
        sbx_air_free(&c);
        buf_free(&b);
        buf_free(&out);
        buf_free(&again);
        sbx_issues_free(&is);
    }
    T_CASE("larger than anything that is read");
    {
        char *big = malloc(SBX_COPY_MAX + 1u);
        sbx_issues is;
        sbx_air a;
        sbx_issues_init(&is);
        if (big != NULL) {
            memset(big, ' ', SBX_COPY_MAX + 1u);
            memcpy(big, "{\"format\": \"openfsd scenario\"}", 30);
            T_EQ_INT(sbx_scenario_read(slice_make(big, SBX_COPY_MAX), &a, &is, NULL), 0);
            sbx_air_free(&a);
            T_EQ_INT(sbx_scenario_read(slice_make(big, SBX_COPY_MAX + 1u), &a, &is, NULL), -1);
            T_ASSERT(has_text(&is, T(sweatbox_reading_too_large), SBX_COPY_MAX / 1024u));
        }
        free(big);
        sbx_issues_free(&is);
    }
}

/* On the ground, as nobody said how high it is: where that is depends on the airport. */
static void test_left_open(void)
{
    static const char text[] = "{\n  \"format\": \"openfsd scenario\",\n  \"version\": 1,\n  \"aircraft\": [\n    {\"callsign\": \"EIN1\", "
                               "\"type\": \"A320\", \"at\": {\"position\": [53.42, -6.27]}},\n    {\"callsign\": \"EIN2\", \"type\": \"A320\", "
                               "\"at\": {\"position\": [53.43, -6.27], \"altitude\": 3000}}\n  ]\n}\n";
    sbx_air s, t;
    sbx_apt a;
    sbx_issues is;
    buf out;
    T_CASE("the altitude and speed of a position, left open");
    buf_init(&out, SBX_FILE_MAX);
    sbx_issues_init(&is);
    sbx_apt_init(&a);
    T_EQ_INT(sbx_scenario_read(slice_cstr(text), &s, &is, NULL), 0);
    T_ASSERT(sbx_acdef_unsaid(&s.e[0].ac, SBX_AC_UNSAID) == (SBX_AC_UNSAID_ALT | SBX_AC_UNSAID_SPEED));
    a.field_ft = 242;
    T_EQ_INT(sbx_air_resolve(&s, &a, &is), 0);
    T_ASSERT(s.e[0].ac.alt_ft == 242 && s.e[0].ac.speed_kt == 0 && s.e[1].ac.alt_ft == 3000 && s.e[1].ac.speed_kt == 220);
    a.field_ft = 2950; /* another airport */
    T_EQ_INT(sbx_air_resolve(&s, &a, &is), 0);
    T_ASSERT(s.e[0].ac.alt_ft == 2950 && s.e[1].ac.alt_ft == 3000 && s.e[1].ac.speed_kt == 0);
    T_EQ_INT(sbx_scenario_write(&s, &out), 0);
    buf_putc(&out, '\0');
    T_EQ_STR(out.p, text);
    buf_reset(&out);
    T_EQ_INT(sbx_air_write(&s, &out, &is), 0);
    T_ASSERT(!has_like(&is, TN(sweatbox_air_write_no_altitude, 2)) && !has_like(&is, TN(sweatbox_air_write_no_altitude, 1)));
    s.e[1].ac.alt_ft = 0; /* set by somebody who does not know of all this */
    s.e[1].ac.speed_kt = 90;
    buf_reset(&out);
    T_EQ_INT(sbx_scenario_write(&s, &out), 0);
    buf_putc(&out, '\0');
    T_ASSERT(strstr(out.p, "\"altitude\": 0, \"speed\": 90}") != NULL);
    sbx_air_free(&s);
    T_CASE("an .air from it without the airport");
    T_EQ_INT(sbx_scenario_read(slice_cstr(text), &t, &is, NULL), 0);
    t.e[0].ac.resolved = t.e[1].ac.resolved = 1;
    buf_reset(&out);
    T_EQ_INT(sbx_air_write(&t, &out, &is), 0);
    T_ASSERT(has_text(&is, TN(sweatbox_air_write_no_altitude, 1), 1));
    sbx_air_free(&t);
    sbx_issues_free(&is);
    buf_free(&out);
}

/* Found by the fuzzer: names with more zeros than one, and parts of a taxiway one on the other, which get names of
 * their own in an .apt and so another order. */
static void test_found(void)
{
    static const char zeros[] = "{\"format\": \"openfsd airport\", \"version\": 1, \"elevation\": 0, \"icao\": \"ZZZZ\", \"runways\": "
                                "[{\"ends\": [{\"name\": \"0009\", \"at\": [53, -6]}, {\"name\": \"0027\", \"at\": [53, -5.98]}]}]}";
    static const char final[] = "{\"format\": \"openfsd scenario\", \"version\": 1, \"aircraft\": [{\"callsign\": \"EIN1\", \"type\": "
                                "\"C172\", \"at\": {\"final\": \"00009\", \"distance\": 5}}]}";
    sbx_apt a, b;
    sbx_air s;
    buf out;
    size_t i, k;
    unsigned seed;
    T_CASE("leading zeros");
    buf_init(&out, SBX_FILE_MAX);
    T_EQ_INT(sbx_airport_read(slice_cstr(zeros), &a, NULL, NULL), 0);
    T_ASSERT(a.ns == 1);
    T_EQ_STR(a.ns ? a.s[0].name : "", "9");
    T_EQ_STR(a.ns ? a.s[0].name2 : "", "27");
    sbx_apt_free(&a);
    T_EQ_INT(sbx_scenario_read(slice_cstr(final), &s, NULL, NULL), 0);
    T_EQ_STR(s.n ? s.e[0].ac.at_name : "", "9");
    sbx_air_free(&s);
    T_CASE("an .apt of parts that lie on each other");
    for (seed = 1; seed <= 60; seed++) {
        unsigned r = seed * 2654435761u;
        sbx_apt_init(&a);
        for (i = 0; i < 12; i++) { /* zigzags over the same few places */
            sbx_surface *x = sbx_apt_add(&a, SBX_TAXIWAY, i % 3 == 1 ? "M" : i % 3 ? "B" : "N", "");
            T_ASSERT(x != NULL);
            for (k = 0; x != NULL && k < 5; k++) {
                sbx_pt p;
                r = r * 1103515245u + 12345u;
                p.lat = 53.42 + 0.0011 * (double)((r >> 16) % 4u);
                p.lon = -6.27 + 0.0017 * (double)((r >> 20) % 4u);
                T_EQ_INT(sbx_surface_insert(x, k, p), 0);
            }
        }
        buf_reset(&out);
        T_EQ_INT(sbx_apt_write(&a, &out, NULL), 0);
        T_EQ_INT(sbx_apt_read(buf_slice(&out), &b, NULL), 0);
        T_EQ_INT(sbx_apt_join(&b, -1), 0);
        sbx_apt_free(&a);
        sbx_apt_free(&b);
    }
    buf_free(&out);
}

/* The most points a surface can have, and one more. */
static void test_most_points(void)
{
    int runway, k, more;
    T_CASE("as many points as there can be");
    for (runway = 0; runway < 2; runway++) {
        for (more = 0; more < 2; more++) {
            const int n = (int)SBX_APT_MAX_POINTS + more - (runway ? 2 : 0);
            buf b;
            sbx_apt a;
            sbx_issues is;
            sbx_issues_init(&is);
            buf_init(&b, SBX_FILE_MAX);
            buf_puts(&b, "{\"format\": \"openfsd airport\", \"version\": 1, ");
            buf_puts(&b, runway ? "\"runways\": [{\"ends\": [{\"name\": \"9\", \"at\": [53, -6]}, {\"name\": \"27\", \"at\": "
                                  "[53, -5.7]}], \"via\": [" : "\"taxiways\": [{\"name\": \"A\", \"lines\": [[");
            for (k = 1; k <= n; k++) {
                char p[48];
                snprintf(p, sizeof p, "%s[53.%s1, -5.%04d]", k > 1 ? "," : "", k & 1 ? "00" : "0", 9999 - k);
                buf_puts(&b, p);
            }
            buf_puts(&b, runway ? "]}]}" : "]]}]}");
            T_EQ_INT(sbx_airport_read(buf_slice(&b), &a, &is, NULL), 0);
            T_ASSERT(a.ns == 1 && a.s[0].npt == SBX_APT_MAX_POINTS);
            T_ASSERT(has_text(&is, T(sweatbox_file_airport_too_many_points), SBX_APT_MAX_POINTS) == more);
            sbx_apt_free(&a);
            sbx_issues_free(&is);
            buf_free(&b);
        }
    }
}

/* Files at the limit: as much of one thing as fits. */
static void test_limits(void)
{
    static const struct {
        const char *before, *one, *after;
    } t[] = {
        {"\"x\": [", "1,", "1]"},
        {"\"stands\": [", "{},", "{}]"},
        {"\"stands\": [", "{\"name\":\"1\",\"at\":[53.42,-6.27]},", "{}]"},
        {"\"stands\": [", "[[],[]],", "{}]"},
        {"\"taxiways\": [{\"name\":\"A\",\"lines\":[", "[[53.42,-6.27],[53.43,-6.28]],", "[]]}]"},
        {"\"taxiways\": [{\"name\":\"A\",\"lines\":[[", "[53.42,-6.27],[53.43,-6.28],", "[53,-6]]]}]"},
        {"\"pavement\": [", "{\"outline\":[[53.42,-6.27],[53.43,-6.28],[53.4,-6.2]]},", "{}]"},
        {"\"pavement\": [{\"outline\":[", "[53.42,-6.27],[53.43,-6.28],[53.4,-6.2],", "[53,-6]]}]"},
        {"", "\"a\": 1, ", "\"b\": 2"},
        {"\"icao\": 1, ", "\"icao\": 1, ", "\"b\": 2"},
        {"\"notes\": [", "\"\",", "\"\"]"},
        {"\"callsigns\": {\"jets\": [", "\"EIN\",", "\"\"]}"},
        {"\"aircraft\": [", "{\"notes\":\"\"},", "{}]"},
        {"\"aircraft\": [", "{\"callsign\":\"EI1\",\"at\":{\"stand\":\"1\"}},", "{}]"},
        {"\"aircraft\": [{\"callsign\":\"EI1\",\"at\":{\"stand\":\"1\"},\"do\":[", "\"sg\",", "\"\"]}]"},
    };
    size_t i;
    int k;
    T_CASE("files at the limit");
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        for (k = 0; k < 2; k++) {
            buf b, out;
            sbx_issues is;
            sbx_issues_init(&is);
            buf_init(&b, 2u * SBX_FILE_MAX);
            buf_init(&out, SBX_FILE_MAX);
            buf_puts(&b, k ? "{\"format\":\"openfsd scenario\",\"version\":1," : "{\"format\":\"openfsd airport\",\"version\":1,");
            buf_puts(&b, t[i].before);
            while (b.len + strlen(t[i].one) + strlen(t[i].after) + 1u <= SBX_FILE_MAX)
                buf_puts(&b, t[i].one);
            buf_puts(&b, t[i].after);
            buf_putc(&b, '}');
            if (k) {
                sbx_air a;
                T_EQ_INT(sbx_scenario_read(buf_slice(&b), &a, &is, NULL), 0);
                T_ASSERT(a.n <= SBX_AIR_MAX_ENTRIES);
                sbx_scenario_write(&a, &out);
                sbx_air_free(&a);
            } else {
                sbx_apt a;
                T_EQ_INT(sbx_airport_read(buf_slice(&b), &a, &is, NULL), i == 4 ? -1 : 0); /* one line 2000 times */
                T_ASSERT(a.ns <= SBX_APT_MAX_SURFACES && a.nring <= SBX_APT_MAX_RINGS);
                sbx_airport_write(&a, &out);
                sbx_apt_free(&a);
            }
            T_ASSERT(is.n <= 501u);
            sbx_issues_free(&is);
            buf_free(&b);
            buf_free(&out);
        }
    }
}

/* An airport of n points in either format: lines of `per` with `ft` feet between their points and `apart` between the
 * lines; across: every other line goes the other way. */
static void ways(buf *b, int apt, int n, int per, double ft, double apart, int across)
{
    int i, k;
    buf_puts(b, apt ? "icao=ZZZZ\r\nfield elevation=0\r\n" : "{\"format\":\"openfsd airport\",\"version\":1,\"stands\":[{}],\"taxiways\":[");
    for (i = 0; i * per < n; i++) {
        buf_puts(b, apt ? "[TAXIWAY " : i ? ",{\"name\":\"" : "{\"name\":\"");
        buf_putc(b, (char)('A' + i % 26));
        buf_puts(b, apt ? "]\r\n" : "\",\"lines\":[[");
        for (k = 0; k < per && i * per + k < n; k++) {
            double x = k * ft / 364567.0, y = (across ? i / 2 : i) * apart / 364567.0;
            if (!apt)
                buf_puts(b, k ? ",[" : "[");
            sbxt_put_num(b, 1 + (across && i % 2 ? y : x), 1, 7);
            buf_putc(b, apt ? ' ' : ',');
            sbxt_put_num(b, 1 + (across && i % 2 ? x : y), 1, 7);
            buf_puts(b, apt ? "\r\n" : "]");
        }
        buf_puts(b, apt ? "" : "]]}");
    }
    buf_puts(b, apt ? "" : "]}");
}

static void refused(slice text, const char *why)
{
    sbx_apt a;
    sbx_issues is;
    sbx_issues_init(&is);
    T_EQ_INT(sbx_airport_read(text, &a, &is, NULL), -1);
    T_ASSERT(a.ns == 0 && a.s == NULL);
    T_EQ_INT((long long)is.n, 1); /* and nothing about what does not matter now */
    T_ASSERT(is.n > 0 && is.v[0].severity == SBX_ERROR && is.v[0].code == SBX_I_TOO_MUCH && strstr(is.v[0].text, why) != NULL);
    sbx_issues_free(&is);
}

/* An airport is refused before it costs anybody much time. */
static void test_too_much(void)
{
    int apt;
    sbx_apt a;
    buf b, out;
    buf_init(&b, SBX_COPY_MAX);
    buf_init(&out, SBX_FILE_MAX);
    for (apt = 0; apt < 2; apt++) {
        T_CASE("as many points as all runways and taxiways can have");
        buf_reset(&b);
        ways(&b, apt, (int)SBX_APT_MAX_WAY_POINTS, 1000, 200.0, 200.0, 0);
        T_EQ_INT(sbx_airport_read(buf_slice(&b), &a, NULL, NULL), 0);
        T_EQ_INT((long long)a.ns, 10);
        buf_reset(&out);
        T_EQ_INT(sbx_airport_write(&a, &out), 0);
        T_CASE("one more, drawn in the editor");
        T_EQ_INT(sbx_surface_insert(&a.s[0], 0, a.s[0].pt[1]), 0);
        T_EQ_INT(sbx_airport_write(&a, &out), SBX_TOO_LARGE);
        sbx_apt_free(&a);
        T_CASE("and in a file");
        buf_reset(&b);
        ways(&b, apt, (int)SBX_APT_MAX_WAY_POINTS + 1, 1000, 200.0, 200.0, 0);
        refused(buf_slice(&b), "more than 10000 points");
        T_CASE("more of them where they cross");
        buf_reset(&b);
        ways(&b, apt, 300, 2, 20000.0, 200.0, 1); /* 75 by 75 */
        refused(buf_slice(&b), "too many places");
        T_CASE("all in one place");
        buf_reset(&b);
        ways(&b, apt, 9000, 1000, 0.5, 0.5, 1);
        refused(buf_slice(&b), "too many places");
    }
    T_CASE("in a scenario");
    buf_reset(&out);
    buf_puts(&out, "{\"format\":\"openfsd scenario\",\"version\":1,\"airport\":");
    buf_reset(&b);
    ways(&b, 0, 9000, 1000, 0.5, 0.5, 1);
    buf_put_slice(&out, buf_slice(&b));
    buf_putc(&out, '}');
    {
        sbx_air s;
        sbx_issues is;
        sbx_issues_init(&is);
        T_EQ_INT(sbx_scenario_read(buf_slice(&out), &s, &is, NULL), -1);
        T_ASSERT(s.own_airport == NULL && s.n == 0 && is.n == 1 && is.v[0].code == SBX_I_TOO_MUCH);
        sbx_issues_free(&is);
    }
    buf_free(&b);
    buf_free(&out);
}

void suite_sbx_native(void)
{
    test_fixtures();
    test_example_plays();
    test_every();
    test_several();
    test_lean();
    test_format_of();
    test_wrong();
    test_refused();
    test_unknown();
    test_details();
    test_left_open();
    test_found();
    test_large();
    test_most_points();
    test_limits();
    test_too_much();
}
