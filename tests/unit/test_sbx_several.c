/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A saved session with several airports (sweatbox/save.c), and scenarios that span airports (air.h, gen.c). */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_worlds.h"
#include "suites.h"
#include "sweatbox/native.h"

#define SAVE_MOST (4u << 20) /* what the server takes when it puts a session away */
#define FILE_MOST (1u << 20) /* and for a file in its library, and on the wire */

static const char head3[] = "openfsd sweatbox session 3\n";

/* ---- airports with a file, as operators load them -------------------------------------------------------------- */

static sbx_field *filed(sbx_apt *a) /* takes it over */
{
    char err[200] = "";
    sbx_field *f;
    buf x;
    buf_init(&x, SBX_FILE_MAX);
    T_EQ_INT(sbx_airport_write(a, &x), 0);
    f = sbx_field_make(buf_slice(&x), 0, err, sizeof err);
    T_EQ_STR(err, "");
    T_ASSERT(f != NULL);
    buf_free(&x);
    sbx_apt_free(a);
    return f;
}

static int put_in(sbx_sim *s, sbx_field *f) /* takes the count over */
{
    char err[200] = "";
    int rc = sbx_sim_add_field(s, f, err, sizeof err);
    sbx_field_drop(f);
    T_EQ_STR(err, "");
    return rc;
}

/* Pavement as drawings of large airports have it: outlines of a hundred points. */
static void pave(sbx_apt *a, size_t outlines)
{
    size_t i, k;
    sbx_pt o = a->s[0].pt[0];
    a->ring = calloc(outlines, sizeof *a->ring);
    T_ASSERT(a->ring != NULL);
    for (i = 0; i < outlines; i++) {
        a->ring[i].pt = calloc(100, sizeof *a->ring[i].pt);
        T_ASSERT(a->ring[i].pt != NULL);
        for (k = 0; k < 100; k++)
            a->ring[i].pt[k] = sbx_offset(o, 3.6 * (double)k, 0.3 + 0.001 * (double)((i * 37u + k * k) % 100u));
        a->ring[i].npt = 100;
    }
    a->nring = outlines;
}

static sbx_field *twin_or_far(const char *icao, double south, size_t outlines)
{
    sbx_apt a;
    T_EQ_INT(strcmp(icao, NAV_TWIN) == 0 ? nav_world_twin_apt(&a) : nav_world_apt(&a), 0);
    copy_str(a.icao, sizeof a.icao, icao);
    if (south > 0.0)
        worlds_to_the_south(&a, south);
    if (outlines > 0)
        pave(&a, outlines);
    return filed(&a);
}

static sbx_sim *empty(uint64_t seed)
{
    const sbx_nav *n = nav_world_twin();
    sbx_sim_config cfg;
    sbx_sim *s;
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = seed;
    cfg.say = play_hear;
    s = sbx_sim_new(&cfg);
    T_ASSERT(s != NULL && n != NULL);
    sbx_sim_set_nav(s, n, "twin");
    sbx_nav_drop(n);
    play_heard[0] = '\0';
    sbx_check_init(&play_check);
    return s;
}

/* XXDB, XXDC, and XXHA 100 miles to the south, which nothing needs. */
static sbx_sim *three(uint64_t seed, size_t outlines)
{
    sbx_sim *s = empty(seed);
    T_EQ_INT(put_in(s, twin_or_far("XXDB", 0.0, outlines)), 0);
    T_EQ_INT(put_in(s, twin_or_far(NAV_TWIN, 0.0, outlines)), 0);
    T_EQ_INT(put_in(s, twin_or_far("XXHA", 100.0, outlines)), 0);
    return s;
}

static int save_in(const sbx_sim *s, buf *x, size_t limit, sbx_layout_name_fn name, void *ctx)
{
    buf_free(x);
    buf_init(x, limit);
    return sbx_sim_save_with(s, x, name, ctx);
}

static void load(sbx_sim *s, const buf *x, sbx_layout_fn layout, void *ctx)
{
    char err[300] = "";
    T_EQ_INT(sbx_sim_load_with(s, buf_slice(x), layout, ctx, err, sizeof err), 0);
    T_EQ_STR(err, "");
}

/* ---- what goes on after loading is what would have been -------------------------------------------------------- */

static void tidy(char *text, size_t cap)
{
    size_t n = strlen(text);
    memset(text + n, 0, cap - n);
}

/* All that people see of it, but for the numbers of its ways and plans, which are the session's. */
static sbx_ac seen_of(const sbx_ac *c)
{
    sbx_ac a = *c;
    a.way = a.way != 0;
    a.then = a.then != 0;
    a.fms = a.fms != 0;
    tidy(a.status, sizeof a.status);
    tidy(a.todo, sizeof a.todo);
    tidy(a.runway, sizeof a.runway);
    tidy(a.hold_short, sizeof a.hold_short);
    tidy(a.on, sizeof a.on);
    tidy(a.next, sizeof a.next);
    tidy(a.approach, sizeof a.approach);
    tidy(a.exit, sizeof a.exit);
    tidy(a.behind, sizeof a.behind);
    tidy(a.contact, sizeof a.contact);
    tidy(a.at, sizeof a.at);
    tidy(a.route, sizeof a.route);
    tidy(a.remarks, sizeof a.remarks);
    tidy(a.dep, sizeof a.dep);
    tidy(a.arr, sizeof a.arr);
    tidy(a.type, sizeof a.type);
    tidy(a.clr, sizeof a.clr);
    return a;
}

static int same_flights(const sbx_sim *s, const sbx_sim *t, const char *after)
{
    size_t i;
    t_checks++;
    if (sbx_sim_count(s) != sbx_sim_count(t)) {
        t_fail(__FILE__, __LINE__, "%u and %u aircraft after \"%s\"", (unsigned)sbx_sim_count(s), (unsigned)sbx_sim_count(t), after);
        return 0;
    }
    for (i = 0; i < sbx_sim_count(s); i++) {
        sbx_ac a = seen_of(sbx_sim_at(s, i)), b = seen_of(sbx_sim_at(t, i));
        if (memcmp(&a, &b, sizeof a) != 0) {
            t_fail(__FILE__, __LINE__, "after \"%s\": %s %s %.9f %.9f %.6f ft %s, %s <> %s %.9f %.9f %.6f ft %s, %s", after, a.callsign, a.at, a.pos.lat, a.pos.lon, a.alt_ft, a.status,
                   a.todo, b.at, b.pos.lat, b.pos.lon, b.alt_ft, b.status, b.todo);
            return 0;
        }
    }
    return 1;
}

/* What was in progress when it was saved, at another airport than the first. */
enum { IN_HOLD = 1, ON_APPROACH = 2, ON_TAXIWAY = 4, IN_PATTERN = 8, ON_THE_WAY = 16, TO_COME = 32, IN_WIND = 64, ALL_OF_IT = 127,
       AT_ANY_TIME = IN_HOLD | ON_APPROACH | ON_TAXIWAY | IN_PATTERN };

static unsigned doing(const sbx_sim *s)
{
    unsigned v = 0;
    size_t i;
    for (i = 0; i < s->st.n; i++) {
        const ac *c = &s->st.a[i];
        if (c->slot == s->primary) {
            v |= c->plan != NULL && !c->pub.on_ground && strcmp(c->plan->arr, NAV_TWIN) == 0 ? ON_THE_WAY : 0u;
            continue;
        }
        v |= c->nav == NAV_FMS && c->fms.hold_n > 0 ? IN_HOLD : 0u;
        v |= c->nav == NAV_FMS && c->plan != NULL && c->fms.cleared != 0 && (size_t)c->fms.leg > c->plan->faf ? ON_APPROACH : 0u;
        v |= c->way != NULL && c->pub.st == SBX_ST_TAXI && c->pub.gs_kt > 5.0 ? ON_TAXIWAY : 0u;
        v |= c->nav == NAV_LEG && c->leg != SBX_ST_FINAL ? IN_PATTERN : 0u;
        v |= !c->pub.on_ground && fabs(c->felt.u) + fabs(c->felt.v) > 5.0 ? IN_WIND : 0u;
    }
    for (i = 0; i < s->st.nw; i++)
        v |= s->st.w[i].slot != s->primary ? TO_COME : 0u;
    return v;
}

static const char entries[] =
    "{\"format\":\"openfsd scenario\",\"version\":2,\"airport\":\"XXDB\",\"aircraft\":["
    "{\"callsign\":\"LATE1\",\"type\":\"A320\",\"after\":70,\"at\":{\"airport\":\"XXDC\",\"stand\":\"S3\"}},"
    "{\"callsign\":\"LATE2\",\"type\":\"B738\",\"after\":170,\"at\":{\"airport\":\"XXDC\",\"final\":\"28L\",\"distance\":8}}]}";

static int read_scenario(const char *text, sbx_air *a)
{
    sbx_issues is;
    int rc;
    sbx_issues_init(&is);
    rc = sbx_scenario_read(slice_cstr(text), a, &is, NULL);
    t_checks++;
    if (rc != 0 || is.errors > 0)
        t_fail(__FILE__, __LINE__, "%s", is.n > 0 ? is.v[0].text : "?");
    sbx_issues_free(&is);
    return rc;
}

static int add_scenario(sbx_sim *s, const char *text, sbx_issues *is)
{
    sbx_air a;
    int n = -1;
    if (read_scenario(text, &a) == 0)
        n = sbx_sim_add_scenario(s, &a, is);
    sbx_air_free(&a);
    return n;
}

static void goes_on(uint32_t seed, unsigned *seen)
{
    sbx_sim *s = three(seed, 0), *t;
    sbx_issues is;
    buf x, y;
    uint32_t v = seed * 7919u, id;
    unsigned i, k;
    T_CASE("save, load and go on");
    buf_init(&x, 1);
    buf_init(&y, 1);
    sbx_issues_init(&is);
    id = play_add(s, "i l j @xxdc/S2 a320");
    OK(id, "taxi 28L cross 16");
    id = play_add(s, "i l j -300 12 9000 a320");
    OK(id, "fp a320 140 xxdb ostim xxdc");
    OK(id, "asfiled");
    worlds_fill(s, seed);
    sbx_sim_here(s, NAV_TWIN);
    worlds_fill(s, seed + 5u);
    T_EQ_INT(add_scenario(s, entries, &is), 2);
    sbx_issues_free(&is);
    s->st.paused = 0; /* a scenario begins when somebody says so */
    OK(0, "wind xxdb 240/15g25");
    OK(0, "wind xxdc 300/22");
    OK(play_add(s, "i l j xxdc/28L 13 a320"), "app xxdc/ils28l");
    OK(play_add(s, "i l j -123 45 6000 a320"), "fh 123");
    id = play_add(s, "i l j xxdc/28L 24 b738");
    OK(id, "hhere r");
    for (i = 0; i < 15; i++) {
        const unsigned now = doing(s);
        const char *line = "loading";
        *seen |= now;
        T_EQ_INT(save_in(s, &x, SAVE_MOST, NULL, NULL), 0);
        T_ASSERT(slice_has_prefix(buf_slice(&x), head3));
        t = empty(seed + 1u);
        load(t, &x, NULL, NULL);
        t->st.paused = 0;
        T_EQ_INT(doing(t), now);
        T_EQ_INT(save_in(t, &y, SAVE_MOST, NULL, NULL), 0); /* what is written is what was read */
        t_checks++;
        if (i == 0 || (now & ~(unsigned)ON_TAXIWAY) == now) {
            if (x.len != y.len || memcmp(x.p, y.p, x.len) != 0) {
                size_t at = 0;
                while (at < x.len && at < y.len && x.p[at] == y.p[at])
                    at++;
                t_fail(__FILE__, __LINE__, "saved again it is another text from byte %u of %u: %.80s <> %.80s", (unsigned)at, (unsigned)x.len, x.p + (at > 30u ? at - 30u : 0),
                       y.p + (at > 30u ? at - 30u : 0));
            }
        }
        for (k = 0; k < 200 && same_flights(s, t, line); k++) {
            if (k % 7u == 0 && sbx_sim_count(s) > 0) {
                int rc;
                size_t w = worlds_dice(&v, (uint32_t)sbx_sim_count(s));
                id = sbx_sim_at(s, w)->id;
                line = worlds_told(&v);
                rc = play_cmd(s, id, line);
                T_EQ_INT(play_cmd(t, sbx_sim_at(t, w)->id, line), rc);
            }
            sbx_sim_step(s);
            sbx_sim_step(t);
        }
        sbx_sim_free(t);
        if (k < 200)
            break;
    }
    buf_free(&x);
    buf_free(&y);
    sbx_sim_free(s);
}

/* ---- how much of the layouts is in it ------------------------------------------------------------------------ */

static size_t times(const buf *x, const char *what)
{
    size_t n = 0, k = strlen(what), i;
    for (i = 0; i + k <= x->len; i++)
        n += memcmp(x->p + i, what, k) == 0;
    return n;
}

/* A library that has every airport but one, as the server has: by name and digest. */
typedef struct {
    sbx_field *v[SBX_SIM_FIELDS];
    size_t n, asked;
    const char *not_this;
} library;

static int name_in(void *ctx, const sbx_field *f, char name[SBX_LAYOUT_NAME_MAX + 1])
{
    library *l = ctx;
    size_t i;
    l->asked++;
    for (i = 0; i < l->n; i++)
        if (l->v[i] == f && (l->not_this == NULL || strcmp(sbx_field_apt(f)->icao, l->not_this) != 0)) {
            snprintf(name, SBX_LAYOUT_NAME_MAX + 1u, "0123456789abcdef %s (as it was)=%%", sbx_field_apt(f)->icao); /* any line of text */
            return 1;
        }
    return 0;
}

static sbx_field *from_library(void *ctx, const char *icao, const char *name)
{
    library *l = ctx;
    size_t i;
    l->asked++;
    for (i = 0; i < l->n; i++)
        if (strcmp(sbx_field_apt(l->v[i])->icao, icao) == 0) {
            T_ASSERT(strstr(name, icao) != NULL && strstr(name, "(as it was)=%") != NULL);
            return sbx_field_keep(l->v[i]);
        }
    return NULL;
}

/* Sixteen airports as large as those of the largest cities, and more than a hundred aircraft. */
static void sizes(void)
{
    sbx_sim *s = empty(3), *t;
    library lib;
    buf x, y;
    unsigned i;
    size_t full, k;
    char icao[8];
    T_CASE("sixteen airports in one session");
    memset(&lib, 0, sizeof lib);
    buf_init(&x, 1);
    buf_init(&y, 1);
    for (i = 0; i < SBX_SIM_FIELDS; i++) {
        snprintf(icao, sizeof icao, i == 0 ? "XXDB" : i == 1 ? NAV_TWIN : "XXH%c", 'A' + (int)i);
        lib.v[i] = twin_or_far(icao, i < 2 ? 0.0 : 90.0 * i, 80);
        T_EQ_INT(put_in(s, sbx_field_keep(lib.v[i])), 0);
        lib.n++;
        sbx_sim_here(s, icao);
        if (i % 2u == 0) /* the others run by themselves, and three of them have nobody */
            worlds_fill(s, i + 1u);
        else if (i < 11u) {
            OK(0, "add i l j 28L 9");
            T_EQ_INT(sbx_sim_work(s, icao, 0), 0);
        }
    }
    play_run(s, 30);
    /* what the server puts away has all of them, and nobody is asked */
    T_EQ_INT(save_in(s, &x, SAVE_MOST, name_in, &lib), 0);
    full = x.len;
    T_ASSERT(full > FILE_MOST && lib.asked == 0);
    T_EQ_INT(times(&x, "\"pavement\""), 16);
    t = empty(4);
    load(t, &x, NULL, NULL);
    T_EQ_INT(t->nfield, 16);
    T_ASSERT(same_flights(s, t, "all of it"));
    sbx_sim_free(t);
    /* a file of 1 MB: those that the library has only by name; but the first one is always there */
    lib.not_this = NAV_TWIN;
    T_EQ_INT(save_in(s, &x, FILE_MOST, name_in, &lib), 0);
    T_EQ_INT(lib.asked, 15);
    T_EQ_INT(times(&x, "\"format\": \"openfsd airport\""), 2);
    t = empty(4);
    lib.asked = 0;
    load(t, &x, from_library, &lib);
    T_EQ_INT(lib.asked, 14);
    T_EQ_INT(t->nfield, 16);
    T_ASSERT(same_flights(s, t, "by name"));
    T_EQ_INT(save_in(t, &y, SAVE_MOST, name_in, &lib), 0); /* and nothing of them is lost */
    T_EQ_INT(y.len, full);
    for (k = 0; k < 50 && same_flights(s, t, "a step"); k++) {
        t->st.paused = 0;
        sbx_sim_step(s);
        sbx_sim_step(t);
    }
    sbx_sim_free(t);
    /* nobody has them: without pavement, first where nobody works */
    T_EQ_INT(save_in(s, &x, full - 1000u, NULL, NULL), 0);
    T_EQ_INT(times(&x, "\"pavement\""), 8);
    T_EQ_INT(save_in(s, &x, FILE_MOST, NULL, NULL), 0);
    T_EQ_INT(times(&x, "\"pavement\""), 0);
    T_EQ_INT(times(&x, "\nfield "), 16);
    t = empty(4);
    load(t, &x, NULL, NULL);
    T_EQ_INT(t->nfield, 16);
    T_ASSERT(same_flights(s, t, "without pavement"));
    for (k = 0; k < 50 && same_flights(s, t, "a step without pavement"); k++) {
        t->st.paused = 0;
        sbx_sim_step(s);
        sbx_sim_step(t);
    }
    sbx_sim_free(t);
    /* and then those that nothing needs are left out: three of them */
    T_EQ_INT(save_in(s, &y, x.len - 1000u, NULL, NULL), 0);
    T_EQ_INT(times(&y, "\nfield "), 13);
    /* less than that is not possible, and it says so */
    T_EQ_INT(save_in(s, &x, y.len - 1000u, NULL, NULL), -1);
    T_ASSERT(x.err);
    for (i = 0; i < SBX_SIM_FIELDS; i++)
        sbx_field_drop(lib.v[i]);
    buf_free(&x);
    buf_free(&y);
    sbx_sim_free(s);
}

/* ---- a layout is gone ------------------------------------------------------------------------------------------ */

static sbx_field *another_one(void *ctx, const char *icao, const char *name) /* somebody has moved the airport since */
{
    (void)ctx;
    (void)name;
    return twin_or_far(icao, 1.0, 0);
}

static void gone(int another)
{
    sbx_sim *s = empty(5), *t;
    library lib;
    sbx_issues is;
    sbx_need need[4];
    buf x;
    uint32_t over, app, hdg, circuit, direct, ground, home;
    size_t had, k;
    T_CASE(another ? "a layout is another one now" : "a layout is gone");
    memset(&lib, 0, sizeof lib);
    sbx_issues_init(&is);
    buf_init(&x, 1);
    T_EQ_INT(put_in(s, twin_or_far("XXDB", 0.0, 0)), 0);
    lib.v[lib.n++] = twin_or_far(NAV_TWIN, 0.0, 300);
    T_EQ_INT(put_in(s, sbx_field_keep(lib.v[0])), 0);
    home = play_add(s, "i l j @S1 a320");
    ground = play_add(s, "i l j @xxdc/S1 a320");
    OK(ground, "taxi 28L");
    OK(ground, "in 60 hold");
    circuit = play_add(s, "v s p xxdc/28L 4");
    OK(circuit, "elb 28L");
    over = play_add(s, "i l j -300 12 9000 a320");
    OK(over, "fp a320 140 xxdb ostim xxdc");
    OK(over, "asfiled");
    app = play_add(s, "i l j xxdc/28L 14 a320");
    OK(app, "app xxdc/ils28l");
    hdg = play_add(s, "i l j xxdc/28L 25 a320");
    OK(hdg, "fh 200");
    direct = play_add(s, "i l j xxdc/28L 30 b738");
    OK(direct, "dct ostim");
    T_EQ_INT(add_scenario(s, entries, &is), 2);
    sbx_issues_free(&is);
    s->st.paused = 0;
    sbx_sim_here(s, NAV_TWIN);
    OK(0, "in 90 add i l j 28L 9");
    sbx_sim_here(s, "");
    play_run(s, 20);
    had = sbx_sim_count(s);
    T_EQ_INT(save_in(s, &x, 100000, name_in, &lib), 0);
    T_ASSERT(times(&x, " name=0123456789abcdef") == 1);
    t = empty(6);
    load(t, &x, another ? another_one : NULL, NULL);
    T_ASSERT(play_was_heard(play_text(TNL(0, sweatbox_notice_layout_gone_with, 1), NAV_TWIN, 1u)));
    T_EQ_INT(sbx_sim_count(t), had - 1u);
    T_ASSERT(sbx_sim_get(t, ground) == NULL && sbx_sim_get(t, home) != NULL && worlds_place(t, NAV_TWIN) == NULL);
    T_EQ_INT(t->st.nl, 0); /* a command to it, and one about that airport */
    T_EQ_INT(sbx_sim_waiting(t, NULL), 2);
    for (k = 0; k < sbx_sim_count(t); k++) { /* the others are where they were, and as fast */
        const sbx_ac *b = sbx_sim_at(t, k), *a = play_at(s, b->id);
        T_EQ_STR(b->at, "XXDB");
        T_ASSERT(a->pos.lat == b->pos.lat && a->pos.lon == b->pos.lon && a->alt_ft == b->alt_ft && a->hdg == b->hdg && a->gs_kt == b->gs_kt && a->jumps == b->jumps);
    }
    T_ASSERT(fabs(sbx_angle(play_at(t, hdg)->want_hdg, 200.0 + 0.0)) < 1e-6);
    T_EQ_INT(play_at(t, circuit)->st, SBX_ST_FLYING);
    T_EQ_INT(play_at(t, over)->lnav, play_at(s, over)->lnav);
    T_EQ_INT(sbx_sim_needs(t, need, 4), 1); /* by those that fly there and those that are to come */
    T_EQ_STR(need[0].icao, NAV_TWIN);
    /* they fly on, none of them jumps, and nothing appears there */
    t->st.paused = 0;
    play_heard[0] = '\0';
    sbx_check_init(&play_check);
    for (k = 0; k < 5u * 80u; k++) {
        static const int which[] = {0, 1, 2, 3, 4};
        const uint32_t id[] = {over, app, hdg, circuit, direct};
        worlds_smooth_step(t, id[which[k % 5u]]);
    }
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_notice_no_airport_yet), "LATE1", NAV_TWIN)));
    T_EQ_INT(sbx_sim_count(t), had - 1u);
    T_EQ_INT(sbx_sim_waiting(t, NULL), 2);
    /* saved in the meantime it still knows that */
    {
        buf y;
        sbx_sim *u = empty(7);
        buf_init(&y, 1);
        T_EQ_INT(save_in(t, &y, SAVE_MOST, NULL, NULL), 0);
        T_ASSERT(slice_has_prefix(buf_slice(&y), head3));
        load(u, &y, NULL, NULL);
        T_EQ_INT(sbx_sim_needs(u, need, 4), 1);
        T_EQ_INT(sbx_sim_waiting(u, NULL), 2);
        T_EQ_INT(put_in(u, sbx_field_keep(lib.v[0])), 0);
        T_EQ_INT(sbx_sim_needs(u, need, 4), 0);
        sbx_sim_free(u);
        buf_free(&y);
    }
    /* and when it is there again, everything goes there again */
    T_EQ_INT(put_in(t, sbx_field_keep(lib.v[0])), 0);
    T_EQ_INT(sbx_sim_needs(t, need, 4), 0);
    PLAY_WHILE(sbx_sim_find(t, "LATE1") == NULL, 30)
        play_step(t);
    T_EQ_STR(play_at(t, sbx_sim_find(t, "LATE1") != NULL ? sbx_sim_find(t, "LATE1")->id : 0)->at, NAV_TWIN);
    T_EQ_STR(play_at(t, sbx_sim_find(t, "LATE1") != NULL ? sbx_sim_find(t, "LATE1")->id : 0)->on, "S3");
    T_EQ_INT(sbx_sim_waiting(t, NULL), 1);
    T_EQ_INT(play_cmd(t, 0, "back 20"), 0); /* to when it was not there: it is now */
    T_EQ_INT(sbx_sim_waiting(t, NULL), 2);
    T_EQ_INT(sbx_sim_needs(t, need, 4), 0);
    t->st.paused = 0;
    sbx_check_init(&play_check);
    PLAY_WHILE(sbx_sim_find(t, "LATE1") == NULL, 40)
        play_step(t);
    PLAY_WHILE(strcmp(play_at(t, over)->at, NAV_TWIN) != 0, 1500)
        worlds_smooth_step(t, over);
    sbx_field_drop(lib.v[0]);
    buf_free(&x);
    sbx_sim_free(s);
    sbx_sim_free(t);
}

/* At any moment, whatever they do there: nothing impossible comes of it, also when the airport is there again. */
static unsigned gone_at_any_time(uint32_t seed)
{
    sbx_sim *s = empty(seed), *t;
    library lib;
    buf x;
    uint32_t v = seed * 104729u;
    unsigned i, k, seen = 0;
    T_CASE("a layout is gone at any moment");
    memset(&lib, 0, sizeof lib);
    buf_init(&x, 1);
    T_EQ_INT(put_in(s, twin_or_far("XXDB", 0.0, 0)), 0);
    lib.v[lib.n++] = twin_or_far(NAV_TWIN, 0.0, 300);
    T_EQ_INT(put_in(s, sbx_field_keep(lib.v[0])), 0);
    OK(0, "wind xxdc 300/22g30");
    sbx_sim_here(s, NAV_TWIN);
    worlds_fill(s, seed);
    for (i = 0; i < 20; i++) {
        for (k = 0; k < 150; k++) {
            if (k % 7u == 0 && sbx_sim_count(s) > 0)
                (void)play_cmd(s, sbx_sim_at(s, worlds_dice(&v, (uint32_t)sbx_sim_count(s)))->id, worlds_told(&v));
            sbx_sim_step(s);
        }
        if (sbx_sim_count(s) < 8u)
            (void)play_cmd(s, 0, worlds_fleet(&v));
        seen |= doing(s);
        T_EQ_INT(save_in(s, &x, 200000, name_in, &lib), 0);
        t = empty(seed + 1u);
        load(t, &x, NULL, NULL);
        t->st.paused = 0;
        T_EQ_INT(t->nfield, 1);
        sbx_check_init(&play_check);
        play_run(t, 20);
        T_EQ_INT(put_in(t, sbx_field_keep(lib.v[0])), 0);
        play_run(t, 20);
        sbx_sim_free(t);
    }
    sbx_field_drop(lib.v[0]);
    buf_free(&x);
    sbx_sim_free(s);
    return seen;
}

/* ---- damaged ones ------------------------------------------------------------------------------------------------ */

static void damaged(void)
{
    static const struct {
        const char *was, *is;
    } bad[] = {
        {"\nfield worked=1", "\nfield icao=XXDB worked=1"}, {"\nfield icao=XXDC", "\nfield icao=XXDB"}, {"\nfield icao=XXDC", "\nfield icao=XXHA"},
        {"\nfield icao=XXDC", "\nfield icao=XX-C"}, {"\nfield icao=XXDC", "\nfield icao=DFLT"}, {"\nfield icao=XXDC", "\nfield"},
        {"\nstate ", "\nstate \nfield icao=XXHA name=x\nstate "}, {" airport=XXDC", " airport=XXQQ"}, {" airport=XXDC", " airport=XXDB1234"}, {" bytes=2", " bytes=9"},
    };
    sbx_sim *s = three(8, 0), *t = empty(9);
    buf x, y;
    size_t i, k, n = 0;
    uint32_t v = 4711;
    char err[400];
    T_CASE("damaged sessions with several airports");
    buf_init(&x, 1);
    buf_init(&y, 1);
    worlds_fill(s, 1);
    sbx_sim_here(s, NAV_TWIN);
    worlds_fill(s, 2);
    play_run(s, 20);
    T_EQ_INT(save_in(s, &x, SAVE_MOST, NULL, NULL), 0);
    for (i = 0; i < sizeof bad / sizeof *bad; i++) {
        const size_t k0 = strlen(bad[i].was);
        size_t at = strlen(head3) + 20u; /* not in the first airport's line */
        while (at + k0 < x.len && memcmp(x.p + at, bad[i].was, k0) != 0)
            at++;
        T_ASSERT(at + k0 < x.len);
        buf_reset(&y);
        y.limit = SAVE_MOST + 100u;
        buf_put(&y, x.p, at);
        buf_puts(&y, bad[i].is);
        buf_put(&y, x.p + at + k0, x.len - at - k0);
        err[0] = '\0';
        t_checks++;
        if (sbx_sim_load(t, buf_slice(&y), err, sizeof err) == 0 || err[0] == '\0' || t->nfield != 0)
            t_fail(__FILE__, __LINE__, "\"%s\" in place of \"%s\" was taken", bad[i].is, bad[i].was);
    }
    /* any byte, any piece missing or there twice: it is refused with a reason, or it is a session that runs */
    for (i = 0; i < 400; i++) {
        size_t at = worlds_dice(&v, 32768) * 32768u + worlds_dice(&v, 32768), many = 1u + worlds_dice(&v, 200);
        at = i % 2u == 0 ? at % x.len : x.len - 1u - at % (x.len / 2u); /* more of the records than of the airports */
        many = at + many > x.len ? x.len - at : many;
        buf_reset(&y);
        buf_put(&y, x.p, at);
        if (i % 3u == 0)
            buf_putc(&y, (char)(32 + worlds_dice(&v, 95)));
        else if (i % 3u == 1u)
            buf_put(&y, x.p + at, 2u * many < x.len - at ? 2u * many : 0);
        k = i % 3u == 0 ? 1u : i % 3u == 1u ? 0 : many;
        buf_put(&y, x.p + at + k, x.len - at - k);
        err[0] = '\0';
        if (sbx_sim_load(t, buf_slice(&y), err, sizeof err) != 0) {
            T_ASSERT(err[0] != '\0');
            continue;
        }
        n++;
        t->st.paused = 0;
        for (k = 0; k < 10; k++)
            sbx_sim_step(t);
        T_EQ_INT(save_in(t, &y, SAVE_MOST, NULL, NULL), 0);
        buf_free(&y);
        buf_init(&y, SAVE_MOST + 100u);
        sbx_sim_free(t);
        t = empty(9);
    }
    T_ASSERT(n > 20u && n < 380u);
    buf_free(&x);
    buf_free(&y);
    sbx_sim_free(s);
    sbx_sim_free(t);
}

/* ---- scenarios ----------------------------------------------------------------------------------------------------- */

static const char spans[] =
    "{\"format\":\"openfsd scenario\",\"version\":2,\"airport\":\"XXDB\",\"airports\":[{\"icao\":\"XXHA\",\"run\":\"by itself\"},"
    "{\"icao\":\"XXDC\",\"top_altitudes\":{\"LUMI\":7000}}],\"top_altitudes\":{\"LUMI\":9000},\"aircraft\":["
    "{\"callsign\":\"HOME1\",\"type\":\"A320\",\"at\":{\"stand\":\"S1\"}},"
    "{\"callsign\":\"HOME2\",\"type\":\"A320\",\"at\":{\"airport\":\"xxdb\",\"final\":\"28L\",\"distance\":8}},"
    "{\"callsign\":\"TWIN1\",\"type\":\"A320\",\"at\":{\"airport\":\"xxdc\",\"stand\":\"S1\"},\"do\":[\"taxi 28L\"]},"
    "{\"callsign\":\"TWIN2\",\"type\":\"A320\",\"at\":{\"airport\":\"XXDC\",\"final\":\"28L\",\"distance\":8}},"
    "{\"callsign\":\"TWIN3\",\"type\":\"C172\",\"at\":{\"airport\":\"XXDC\",\"radial\":200,\"distance\":5}},"
    "{\"callsign\":\"TWIN4\",\"type\":\"A320\",\"after\":60,\"at\":{\"airport\":\"XXDC\",\"stand\":\"S4\"}},"
    "{\"callsign\":\"FAR1\",\"type\":\"A320\",\"at\":{\"airport\":\"XXHA\",\"stand\":\"S2\"}},"
    "{\"callsign\":\"NONE1\",\"type\":\"A320\",\"at\":{\"airport\":\"XXHB\",\"stand\":\"S2\"}},"
    "{\"callsign\":\"NONE2\",\"type\":\"A320\",\"after\":60,\"at\":{\"airport\":\"XXHB\",\"stand\":\"S2\"}}]}";

static const sbx_ac *named(const sbx_sim *s, const char *callsign, const char *at)
{
    const sbx_ac *a = sbx_sim_find(s, callsign);
    t_checks++;
    if (a == NULL || strcmp(a->at, at) != 0)
        t_fail(__FILE__, __LINE__, "%s is %s%s", callsign, a != NULL ? "at " : "not there", a != NULL ? a->at : "");
    return a != NULL ? a : play_at(s, 0);
}

static void scenario(void)
{
    sbx_sim *s = three(10, 0), *t = three(11, 0);
    sbx_issues is;
    sbx_air a, b;
    buf x;
    size_t i;
    T_CASE("a scenario that spans airports");
    sbx_issues_init(&is);
    buf_init(&x, SBX_FILE_MAX);
    T_EQ_INT(add_scenario(s, spans, &is), 7);
    T_EQ_INT(is.errors, 2); /* nobody has XXHB */
    for (i = 0; i < is.n; i++)
        T_EQ_STR(is.v[i].text, play_text(TE(sweatbox_scenario_no_airport), i ? "NONE2" : "NONE1", "XXHB"));
    T_ASSERT(worlds_place(s, "XXDB")->worked && worlds_place(s, NAV_TWIN)->worked && !worlds_place(s, "XXHA")->worked);
    T_EQ_STR(named(s, "HOME1", "XXDB")->on, "S1");
    T_EQ_STR(named(s, "HOME2", "XXDB")->runway, "28L");
    T_EQ_STR(named(s, "TWIN1", NAV_TWIN)->on, "S1");
    T_EQ_STR(named(s, "TWIN2", NAV_TWIN)->runway, "28L");
    named(s, "TWIN3", NAV_TWIN);
    T_EQ_STR(named(s, "FAR1", "XXHA")->on, "S2");
    T_EQ_INT(worlds_place(s, NAV_TWIN)->waiting, 1);
    T_EQ_INT(fms_top_set(s, "XXDB", "LUMI1A"), 9000);
    T_EQ_INT(fms_top_set(s, NAV_TWIN, "LUMI1A"), 7000);
    /* what the session is as a scenario is the same session again */
    T_CASE("a session with several airports as a scenario");
    sbx_air_init(&a);
    T_EQ_INT(sbx_sim_to_scenario(s, &a), 0);
    T_EQ_INT(sbx_scenario_write(&a, &x), 0);
    sbx_issues_free(&is);
    T_EQ_INT(sbx_scenario_read(buf_slice(&x), &b, &is, NULL), 0);
    T_EQ_INT(is.n, 0);
    buf_reset(&x);
    T_EQ_INT(sbx_scenario_write(&b, &x), 0);
    T_ASSERT(times(&x, "\"version\": 2") == 1 && times(&x, "by itself") == 1 && times(&x, "\"airport\": \"XXDC\"") == 4 && times(&x, "\"LUMI\": 7000") == 1);
    T_EQ_INT(sbx_sim_add_scenario(t, &b, &is), 7);
    T_EQ_INT(is.errors, 0);
    T_EQ_INT(sbx_sim_count(t), sbx_sim_count(s));
    T_EQ_INT(sbx_sim_waiting(t, NULL), 1);
    for (i = 0; i < sbx_sim_count(s); i++) {
        const sbx_ac *p = sbx_sim_at(s, i), *q = named(t, p->callsign, p->at);
        T_ASSERT(sbx_dist_ft(p->pos, q->pos) < 10.0 && fabs(p->alt_ft - q->alt_ft) < 1.0 && fabs(sbx_angle(p->hdg, q->hdg)) < 1.0);
        T_EQ_STR(p->on, q->on);
    }
    for (i = 0; i < 3; i++) {
        const char *icao = i == 0 ? "XXDB" : i == 1 ? NAV_TWIN : "XXHA";
        const int worked = worlds_place(s, icao)->worked;
        T_EQ_INT(worlds_place(t, icao)->worked, worked);
    }
    T_EQ_INT(fms_top_set(t, NAV_TWIN, "LUMI1A"), 7000);
    s->st.paused = 0;
    play_run(s, 70);
    T_EQ_STR(named(s, "TWIN4", NAV_TWIN)->on, "S4");
    T_ASSERT(sbx_sim_find(s, "TWIN1") != NULL && sbx_sim_find(s, "TWIN1")->gs_kt > 0.0);
    /* one with its first airport only is what it always was */
    T_CASE("a session with one airport as a scenario");
    sbx_sim_free(t);
    t = three(12, 0);
    worlds_fill(t, 3);
    sbx_air_free(&a);
    T_EQ_INT(sbx_sim_to_scenario(t, &a), 0);
    buf_reset(&x);
    T_EQ_INT(sbx_scenario_write(&a, &x), 0);
    T_ASSERT(times(&x, "\"version\": 1") == 1 && times(&x, "\"airports\"") == 0 && a.nmore == 0);
    T_EQ_INT(sbx_sim_work(t, "XXHA", 1), 0); /* somebody works there, although it has no aircraft */
    sbx_air_free(&a);
    T_EQ_INT(sbx_sim_to_scenario(t, &a), 0);
    T_ASSERT(a.nmore == 1 && strcmp(a.more[0].icao, "XXHA") == 0 && !a.more[0].alone);
    sbx_air_free(&a);
    sbx_air_free(&b);
    sbx_issues_free(&is);
    buf_free(&x);
    sbx_sim_free(s);
    sbx_sim_free(t);
}

void suite_sbx_several(void)
{
    uint32_t i;
    unsigned seen = 0;
    for (i = 1; i <= 6 || (i <= 30 && seen != ALL_OF_IT); i++)
        goes_on(i, &seen);
    T_EQ_INT(seen, ALL_OF_IT);
    sizes();
    gone(0);
    gone(1);
    for (i = 1, seen = 0; i <= 8 || (i <= 40 && (seen & AT_ANY_TIME) != AT_ANY_TIME); i++)
        seen |= gone_at_any_time(i);
    T_EQ_INT(seen & AT_ANY_TIME, AT_ANY_TIME);
    damaged();
    scenario();
}
