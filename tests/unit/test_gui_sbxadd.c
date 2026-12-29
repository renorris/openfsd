/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The form for new aircraft without its window (gui/sbxadd.h): the kinds, the runway in use, the stands that are free, the place
 * behind those on final; and that the simulation takes every command the form can make, and adds as many as were asked for. */
#include <math.h>
#include <string.h>

#include "gui/sbxadd.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/native.h"
#include "sweatbox/types.h"

#define MANY 400

static v2_sbx_aircraft seen[MANY];

/* What the server sends of all of them. */
static size_t look(const sbx_sim *s)
{
    size_t i, n = sbx_sim_count(s);
    T_ASSERT(n <= MANY);
    n = n > MANY ? MANY : n;
    for (i = 0; i < n; i++) {
        const sbx_ac *c = sbx_sim_at(s, i);
        v2_sbx_aircraft *a = &seen[i];
        memset(a, 0, sizeof *a);
        snprintf(a->type, sizeof a->type, "%s", c->type);
        snprintf(a->runway, sizeof a->runway, "%s", c->runway);
        snprintf(a->on, sizeof a->on, "%s", c->on);
        a->engine = (uint8_t)c->engine;
        a->weight = (uint8_t)c->weight;
        a->rules = (uint8_t)c->rules;
        a->on_ground = c->on_ground != 0;
        a->st = (uint8_t)c->st;
        a->lat_e7 = (int32_t)lround(c->pos.lat * 1e7);
        a->lon_e7 = (int32_t)lround(c->pos.lon * 1e7);
    }
    return n;
}

static sba_form form(int how, int kind, int count)
{
    sba_form f;
    memset(&f, 0, sizeof f);
    f.how = how;
    f.kind = kind;
    f.count = count;
    f.gap = 5.0;
    f.bearing = 360;
    f.alt = 5000;
    snprintf(f.runway, sizeof f.runway, "28R");
    return f;
}

/* All commands of the form, one after the other. How many were refused. */
static int give(sbx_sim *s, const char *lines)
{
    char one[200];
    int no = 0;
    while (*lines != '\0') {
        size_t n = strcspn(lines, ";");
        T_ASSERT(n < sizeof one);
        n = n < sizeof one ? n : sizeof one - 1u;
        memcpy(one, lines, n);
        one[n] = '\0';
        if (play_cmd(s, 0, one) != 0) {
            printf("  \"%s\": %s\n", one, play_said);
            no++;
        }
        lines += n + (lines[n] == ';');
    }
    return no;
}

static void test_kinds(void)
{
    size_t i, of_none = 0;
    int k, other;
    char z[64], type[16];
    for (k = 0; k < SBA_KINDS; k++) {
        T_ASSERT(sba_kind_name(k)[0] != '\0');
        for (other = 0; other < k; other++)
            T_ASSERT(strcmp(sba_kind_name(k), sba_kind_name(other)) != 0);
        sba_kind_like(k, z, sizeof z);
        T_ASSERT((z[0] == '\0') == (k == SBA_MIXED));
        if (k == SBA_MIXED)
            continue;
        i = strcspn(z, ",");
        T_ASSERT(i > 0 && i < sizeof type);
        memcpy(type, z, i);
        type[i] = '\0';
        T_EQ_INT(sba_kind_of(type), k);
    }
    /* the types themselves: nearly all are of a kind that has a name */
    for (i = 0; i < sbx_type_count(); i++)
        of_none += sba_kind_of(sbx_type_at(i)->icao) < 0;
    T_ASSERT(of_none * 10u < sbx_type_count());
    T_EQ_INT(sba_kind_of("NONE"), -1);
    T_EQ_STR(sba_kind_name(-1), "");
    T_EQ_STR(sba_kind_name(SBA_KINDS), "");
}

static void test_rules(void)
{
    sba_form f = form(SBA_STAND, SBA_LIGHT, 1);
    char z[80];
    T_EQ_INT(sba_rules(&f), 'V');
    f.kind = SBA_AIRLINER;
    T_EQ_INT(sba_rules(&f), 'I');
    sba_one(&f, "@GA1", z, sizeof z);
    T_EQ_STR(z, "add i l j @ga1");
    snprintf(f.type, sizeof f.type, "C172"); /* the type counts, not the kind that was there before */
    T_EQ_INT(sba_rules(&f), 'V');
    sba_one(&f, "28R 8", z, sizeof z);
    T_EQ_STR(z, "add v s p 28r 8 C172");
    f.rules = 'I';
    sba_one(&f, "@1", z, sizeof z);
    T_EQ_STR(z, "add i s p @1 C172");
}

static void test_runway(void)
{
    sbx_apt a;
    v2_sbx_aircraft flying[4];
    sbx_runway r, other;
    size_t i;
    char rw[SBX_NAME_MAX + 1];
    play_airport(EIDW, &a);
    memset(flying, 0, sizeof flying);
    T_EQ_INT(sba_runway(&a, flying, 0, 1, 'I', rw), 0);
    T_ASSERT(sbx_apt_runway(&a, rw, &r) == 0);
    for (i = 0; i < a.ns; i++)
        if (a.s[i].kind == SBX_RUNWAY && sbx_apt_runway(&a, a.s[i].name, &other) == 0)
            T_ASSERT(other.length_ft <= r.length_ft + 1.0);
    T_EQ_INT(sba_runway(NULL, flying, 0, 1, 'I', rw), 0);
    T_EQ_STR(rw, "");
    /* two light ones come to 16, an airliner to 28R: the next airliner goes there too, and the next light one to 16 */
    snprintf(flying[0].runway, sizeof flying[0].runway, "16");
    flying[0].st = SBX_ST_DOWNWIND;
    flying[0].rules = 'V';
    flying[1] = flying[0];
    flying[1].st = SBX_ST_FLYING;
    snprintf(flying[2].runway, sizeof flying[2].runway, "28R");
    flying[2].st = SBX_ST_FINAL;
    flying[2].rules = 'I';
    snprintf(flying[3].runway, sizeof flying[3].runway, "28L"); /* it departs: that is no runway to land on */
    flying[3].st = SBX_ST_TAXI;
    flying[3].rules = 'I';
    flying[3].on_ground = 1;
    T_EQ_INT(sba_runway(&a, flying, 4, 1, 'I', rw), 2);
    T_EQ_STR(rw, "28R");
    T_EQ_INT(sba_runway(&a, flying, 4, 1, 'V', rw), 2);
    T_EQ_STR(rw, "16");
    T_EQ_INT(sba_runway(&a, flying, 4, 0, 'I', rw), 2);
    T_EQ_STR(rw, "28L");
    T_EQ_INT(sba_runway(&a, flying, 2, 1, 'I', rw), 1); /* only light ones there: a hint, no more */
    T_EQ_STR(rw, "16");
    /* better than nothing: where the others go */
    T_EQ_INT(sba_runway(&a, flying + 3, 1, 1, 'I', rw), 1);
    T_EQ_STR(rw, "28L");
    sbx_apt_free(&a);
}

/* What a scenario brings later is known before it comes. */
static void test_scenario(void)
{
    static const char Z[] = "{\"format\": \"openfsd scenario\", \"version\": 1, \"title\": \"T\", \"airport\": \"EIDW\", \"aircraft\": [\n"
                            "{\"callsign\": \"A1\", \"type\": \"A320\", \"at\": {\"final\": \"28L\", \"distance\": 8}, \"plan\": {\"rules\": \"IFR\"}},\n"
                            "{\"callsign\": \"A2\", \"type\": \"A320\", \"at\": {\"final\": \"28R\", \"distance\": 8}, \"plan\": {\"rules\": \"IFR\"}},\n"
                            "{\"callsign\": \"A3\", \"type\": \"A320\", \"at\": {\"final\": \"28R\", \"distance\": 14}, \"plan\": {\"rules\": \"IFR\"}, \"after\": 60},\n"
                            "{\"callsign\": \"C1\", \"type\": \"C172\", \"at\": {\"final\": \"16\", \"distance\": 4}, \"plan\": {\"rules\": \"VFR\"}},\n"
                            "{\"callsign\": \"D1\", \"type\": \"A320\", \"at\": {\"stand\": \"101\"}, \"plan\": {\"rules\": \"IFR\"}}]}\n";
    char rw[SBX_NAME_MAX + 1];
    sbx_air a;
    sbx_air_init(&a);
    T_EQ_INT(sba_air_runway(&a, 'I', rw), 0);
    T_EQ_STR(rw, "");
    T_ASSERT(sbx_scenario_read(slice_cstr(Z), &a, NULL, NULL) == 0);
    T_EQ_INT(sba_air_runway(&a, 'I', rw), 2);
    T_EQ_STR(rw, "28R");
    T_EQ_INT(sba_air_runway(&a, 'V', rw), 1);
    T_EQ_STR(rw, "16");
    sbx_air_free(&a);
}

/* "Add 3 arrivals, 5 NM apart", behind those who are there. */
static void test_stream(void)
{
    sbx_sim *s = play_start(5);
    const sbx_apt *a = sbx_sim_airport(s);
    sba_form f = form(SBA_FINAL, SBA_AIRLINER, 3);
    char z[SBA_LINES];
    size_t n, i;
    double first;
    sbx_runway r;
    T_EQ_INT(sba_lines(&f, a, seen, 0, z, sizeof z), 1);
    T_EQ_STR(z, "arrivals 28r 3 5 j");
    T_EQ_INT(give(s, z), 0);
    n = look(s);
    T_EQ_INT(n, 3);
    T_ASSERT(sbx_apt_runway(a, "28R", &r) == 0);
    first = 0.0;
    for (i = 0; i < n; i++) {
        double d = sbx_dist_nm(sbx_sim_at(s, i)->pos, r.threshold);
        T_ASSERT(i == 0 || (d >= first + 5.0 && d < first + 9.0)); /* 5 when they land: farther out they are faster */
        first = d;
    }
    /* one more: at least the spacing behind the last; and one at a distance that somebody chose */
    f.count = 1;
    T_ASSERT(sba_first(&f, a, seen, n) >= first + 5.0 && sba_first(&f, a, seen, n) < first + 9.0);
    f.miles = 4.0;
    T_EQ_INT(sba_lines(&f, a, seen, n, z, sizeof z), 1);
    T_EQ_STR(z, "add i l j 28r 4");
    /* another kind has no command of its own for several: one by one, each behind the one before */
    f = form(SBA_FINAL, SBA_HEAVY, 2);
    T_EQ_INT(sba_lines(&f, a, seen, 0, z, sizeof z), 2);
    T_EQ_STR(z, "add i h j 28r 8;add i h j 28r 13");
    f.gap = 2.5;
    T_EQ_INT(sba_lines(&f, a, seen, 0, z, sizeof z), 2);
    T_EQ_STR(z, "add i h j 28r 8;add i h j 28r 10.5");
    f.runway[0] = '\0';
    T_EQ_INT(sba_lines(&f, a, seen, 0, z, sizeof z), 0);
    T_EQ_STR(z, "");
    sbx_sim_free(s);
}

static void test_stands(void)
{
    sbx_sim *s = play_start(6);
    const sbx_apt *a = sbx_sim_airport(s);
    sba_form f = form(SBA_STAND, SBA_HEAVY, 4);
    char z[SBA_LINES], first[SBX_NAME_MAX + 1];
    long at;
    size_t n, i, k;
    snprintf(first, sizeof first, "%s", sba_next_stand(&f, a, seen, 0));
    at = sbx_apt_find(a, SBX_PARKING, first, NULL);
    T_ASSERT(at >= 0 && sba_stand_free(a, seen, 0, (size_t)at));
    T_EQ_INT(sba_lines(&f, a, seen, 0, z, sizeof z), 4); /* on four stands */
    T_EQ_INT(give(s, z), 0);
    n = look(s);
    T_EQ_INT(n, 4);
    for (i = 0; i < n; i++)
        for (k = 0; k < i; k++)
            T_ASSERT(strcmp(seen[i].on, seen[k].on) != 0);
    T_ASSERT(!sba_stand_free(a, seen, n, (size_t)at) && strcmp(sba_next_stand(&f, a, seen, n), first) != 0);
    /* the stand that was chosen is the first one's */
    f = form(SBA_STAND, SBA_BUSINESS, 2);
    for (i = 0; i < a->ns && !sba_stand_free(a, seen, n, i); i++) {}
    T_ASSERT(i < a->ns);
    if (i < a->ns) {
        char begin[40];
        snprintf(f.stand, sizeof f.stand, "%s", a->s[i].name);
        T_EQ_INT(sba_lines(&f, a, seen, n, z, sizeof z), 2);
        sba_one(&f, "@", begin, sizeof begin);
        T_ASSERT(strncmp(z, begin, strlen(begin)) == 0 && strchr(z, ';') != NULL);
        T_EQ_INT(give(s, z), 0);
    }
    sbx_sim_free(s);
}

/* Whatever is chosen in the form, the simulation does it, and so many are there. */
static void test_all(void)
{
    static const int COUNT[] = {1, 2, 5, 12};
    static const char *const TYPE[] = {"", "A388", "C172", "DH8D"};
    int how, kind, c, t, v, said = 0;
    char z[SBA_LINES];
    for (how = SBA_STAND; how <= SBA_INBOUND; how++)
        for (kind = 0; kind < SBA_KINDS; kind++) {
            sbx_sim *s = play_start((uint64_t)(100 + how * 20 + kind));
            const sbx_apt *a = sbx_sim_airport(s);
            for (c = 0; c < 4; c++)
                for (t = 0; t < 4; t++)
                    for (v = 0; v < 3; v++) {
                        sba_form f = form(how, kind, COUNT[c]);
                        size_t n;
                        int lines;
                        snprintf(f.type, sizeof f.type, "%s", TYPE[t]);
                        f.rules = "\0IV"[v];
                        sbx_sim_delete_all(s);
                        n = look(s);
                        lines = sba_lines(&f, a, seen, n, z, sizeof z);
                        T_ASSERT(lines == 1 || lines == COUNT[c] || (how == SBA_STAND && lines < COUNT[c])); /* as many as there are stands for */
                        T_EQ_INT(give(s, z), 0);
                        T_EQ_INT(sbx_sim_count(s), (how == SBA_STAND || lines != 1) && lines != 1 ? lines : COUNT[c]);
                        said += lines;
                    }
            sbx_sim_free(s);
        }
    T_ASSERT(said > 1000);
}

static void test_named(void)
{
    T_EQ_INT(sba_named("Aircraft added: EIN12, type A320", "EIN12"), 16);
    T_EQ_INT(sba_named("Aircraft added: EIN123, type A320", "EIN12"), -1); /* the whole name */
    T_EQ_INT(sba_named("XEIN12 EIN12", "EIN12"), 7);
    T_EQ_INT(sba_named("EIN12", ""), -1);
}

/* Routes as people paste them, places on them as people type them, and the command for that. */
static void test_route(void)
{
    static const struct {
        const char *typed, *is;
    } R[] = {{"sokra ux14 lumix", "SOKRA UX14 LUMIX"},
             {"  XXFA\tKUGAN\r\n X7  BANOR\n", "XXFA KUGAN X7 BANOR"},
             {"-N0450F330 SOKRA UX14 LUMIX/N0420F290 LUMI2R XXDB0045", "N0450F330 SOKRA UX14 LUMIX/N0420F290 LUMI2R XXDB"},
             {"XXFA0930 KUGAN XXDB", "XXFA KUGAN XXDB"},
             {"XXFA/28L KUGAN DCT XXDB/10R", "XXFA/28L KUGAN DCT XXDB/10R"},
             {"XXFA..KUGAN.X7.BANOR..XXDB", "XXFA KUGAN X7 BANOR XXDB"},
             {"5330N01000W LUMIX", "5330N01000W LUMIX"},
             {"", ""}};
    static const struct {
        const char *typed, *is, *name;
        double nm;
    } P[] = {{"lumix", "LUMIX", "LUMIX", 0},       {"lumix-20", "LUMIX-20", "LUMIX", -20}, {" lumix + 5.5", "LUMIX+5.5", "LUMIX", 5.5},
             {"lumi2r", "LUMI2R", "LUMI2R", 0},    {"40%", "40%", "", 40},                 {"xxdb-60", "XXDB-60", "XXDB", -60},
             {"100%", "100%", "", 100}};
    static const char *const bad[] = {"", " ", "x", "-20", "+", "%", "140%", "lumix-", "lumix-900", "lumix?", "4%0", "a very long name of a place", "|", "a;b"};
    sba_form f = form(SBA_ROUTE, SBA_AIRLINER, 1);
    char z[SBA_WAY], place[SBA_PLACE], name[24], middle[24], list[SBA_USED * 40], line[SBX_LINE_MAX + 2];
    double nm;
    size_t i;
    sbx_along w;
    T_CASE("routes from anywhere");
    for (i = 0; i < sizeof R / sizeof R[0]; i++) {
        sba_route_clean(R[i].typed, z, sizeof z);
        T_EQ_STR(z, R[i].is);
    }
    sba_route_clean("SOKRA UX14 LUMIX", z, 9); /* one that is too long is cut, and ends */
    T_ASSERT(strlen(z) < 9u);
    sba_route_name("N0450F330 SOKRA UX14 LUMIX XXDB", name, sizeof name, middle, sizeof middle);
    T_EQ_STR(name, "SOKRA - XXDB");
    T_EQ_STR(middle, "UX14 LUMIX");
    T_CASE("places on it");
    for (i = 0; i < sizeof P / sizeof P[0]; i++) {
        T_EQ_INT(sba_place_read(P[i].typed, place), 1);
        T_EQ_STR(place, P[i].is);
        T_EQ_INT(sba_place_parts(place, name, &nm), 1);
        T_EQ_STR(name, P[i].name);
        T_ASSERT(fabs(nm - P[i].nm) < 1e-9);
    }
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++)
        T_EQ_INT(sba_place_read(bad[i], place), 0);
    T_CASE("the place so many miles along");
    memset(&w, 0, sizeof w);
    w.n = 4;
    snprintf(w.p[0].name, sizeof w.p[0].name, "SOKRA");
    w.p[1].nm = 20.0; /* a bend without a name */
    snprintf(w.p[2].name, sizeof w.p[2].name, "LUMIX");
    w.p[2].nm = 50.0;
    snprintf(w.p[3].name, sizeof w.p[3].name, "DB501");
    w.p[3].nm = 76.0;
    w.most = 76.0;
    w.all = 110.0;
    T_EQ_INT(sba_place_at(&w, 38.0, place), 0);
    T_EQ_STR(place, "LUMIX-12");
    T_EQ_INT(sba_place_at(&w, 50.0, place), 0);
    T_EQ_STR(place, "LUMIX");
    T_EQ_INT(sba_place_at(&w, 0.0, place), 0);
    T_EQ_STR(place, "SOKRA");
    T_CASE("the command");
    snprintf(f.route, sizeof f.route, "SOKRA UX14 LUMIX LUMI2R XXDB");
    f.fits = 1;
    f.alt = -1;
    T_EQ_INT(sba_route_line(&f, "", line, sizeof line), 1);
    T_EQ_STR(line, "add rte sokra ux14 lumix lumi2r xxdb");
    snprintf(f.place, sizeof f.place, "LUMIX-20");
    f.alt = 24000;
    T_EQ_INT(sba_route_line(&f, "EIN1/A320", line, sizeof line), 1);
    T_EQ_STR(line, "add lumix-20 fl240 as ein1/a320 rte sokra ux14 lumix lumi2r xxdb");
    f.count = 3;
    f.gap = 10.0;
    f.alt = -1;
    T_EQ_INT(sba_route_line(&f, "", line, sizeof line), 1);
    T_EQ_STR(line, "arrivals lumix-20 3 10 rte sokra ux14 lumix lumi2r xxdb");
    T_EQ_INT(sba_route_line(&f, "", line, 30), 0); /* no room: never a part of it */
    T_CASE("used before");
    list[0] = '\0';
    T_EQ_INT(sba_used_at(list, 0, z, sizeof z), 0);
    sba_used_put(list, sizeof list, "A B");
    sba_used_put(list, sizeof list, "C D");
    sba_used_put(list, sizeof list, "A B"); /* again: it goes to the front, and is there once */
    T_EQ_STR(list, "A B|C D");
    for (i = 0; i < 9; i++) {
        char r[24];
        snprintf(r, sizeof r, "FIX%u X7 END", (unsigned)i);
        sba_used_put(list, sizeof list, r);
    }
    T_EQ_INT(sba_used_at(list, 0, z, sizeof z), 1);
    T_EQ_STR(z, "FIX8 X7 END");
    T_EQ_INT(sba_used_at(list, SBA_USED - 1, z, sizeof z), 1);
    T_EQ_STR(z, "FIX3 X7 END");
    T_EQ_INT(sba_used_at(list, SBA_USED, z, sizeof z), 0);
}

void suite_gui_sbxadd(void)
{
    test_kinds();
    test_rules();
    test_runway();
    test_scenario();
    test_stream();
    test_stands();
    test_all();
    test_named();
    test_route();
}
