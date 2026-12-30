/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What keeps one sweatbox from holding up a server: work that is done in
 * pieces and comes out the same however it is cut, limits for one command,
 * for an airport and for the past, and that whatever got in can be saved and
 * loaded. */
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sbx_play.h"
#include "suites.h"
#include "v2/msg.h"

/* ---- in pieces ------------------------------------------------------------------- */

static int stop_now(void *u)
{
    (*(unsigned *)u)++;
    return 0;
}

static buf text_of(const sbx_sim *s)
{
    buf b;
    buf_init(&b, 1u << 24);
    T_EQ_INT(sbx_sim_save(s, &b), 0);
    return b;
}

static void same(const char *file, int line, const sbx_sim *a, const sbx_sim *b)
{
    buf x = text_of(a), y = text_of(b);
    size_t i, k;
    t_checks++;
    if (!slice_eq(buf_slice(&x), buf_slice(&y))) {
        for (i = 0; i < x.len && i < y.len && x.p[i] == y.p[i]; i++) {}
        for (k = i; k > 0 && x.p[k - 1u] != '\n'; k--) {}
        t_fail(file, line, "not the same: \"%.200s\" and \"%.200s\"", x.p + k, y.p + k);
    }
    buf_free(&x);
    buf_free(&y);
}
#define SAME(a, b) same(__FILE__, __LINE__, (a), (b))

static const char SCENARIO[] =
    "{\"format\": \"openfsd scenario\", \"version\": 1, \"airport\": \"EIDW\", \"aircraft\": [\n"
    "{\"callsign\": \"EIN1\", \"type\": \"A320\", \"at\": {\"stand\": \"101\"}, \"do\": [\"sq 4321\", \"taxi nowhere\", \"remarks first\"]},\n"
    "{\"callsign\": \"EIN2\", \"type\": \"A320\", \"at\": {\"stand\": \"102\"}, \"do\": [\"sq 4322\", \"in 3 remarks later\", \"un\"]},\n"
    "{\"callsign\": \"EIN3\", \"type\": \"A320\", \"at\": {\"stand\": \"103\"}, \"after\": 5, \"do\": [\"sq 4323\", \"in 2 p\"]},\n"
    "{\"callsign\": \"EIN4\", \"type\": \"A320\", \"at\": {\"stand\": \"104\"}, \"after\": 5, \"do\": [\"del\", \"sq 4324\"]}\n"
    "]}\n";

static int add(sbx_sim *s, const char *text)
{
    sbx_air air;
    sbx_issues is;
    size_t i;
    int n;
    sbx_issues_init(&is);
    if (sbx_scenario_read(slice_cstr(text), &air, &is, NULL) != 0)
        t_fail(__FILE__, __LINE__, "%s", is.n > 0 ? is.v[0].text : "no scenario");
    n = sbx_sim_add_scenario(s, &air, &is);
    for (i = 0; i < is.n; i++)
        if (is.v[i].severity == SBX_ERROR)
            t_fail(__FILE__, __LINE__, "%s", is.v[i].text);
    sbx_issues_free(&is);
    sbx_air_free(&air);
    return n;
}

static sbx_sim *again(const sbx_sim *s)
{
    sbx_sim_config cfg;
    sbx_sim *t;
    buf b = text_of(s);
    char err[200] = "";
    memset(&cfg, 0, sizeof cfg);
    cfg.say = play_hear;
    t = sbx_sim_new(&cfg);
    if (sbx_sim_load(t, buf_slice(&b), err, sizeof err) != 0)
        t_fail(__FILE__, __LINE__, "%s", err);
    sbx_sim_set_paused(t, s->st.paused);
    buf_free(&b);
    return t;
}

/* What an arrival is to do after its landing can stand in the scenario: it is on final when it gets its commands. */
static void test_arrival(void)
{
    sbx_sim *s = play_start(5);
    T_CASE("an arrival whose first commands say where to leave the runway and where to park");
    T_EQ_INT(add(s, "{\"format\": \"openfsd scenario\", \"version\": 1, \"airport\": \"EIDW\", \"aircraft\": [\n"
                    "{\"callsign\": \"EIN1\", \"type\": \"A320\", \"at\": {\"final\": \"10R\", \"distance\": 4}, \"do\": [\"exit b7\", \"taxi @101\"]}]}\n"),
             1);
    OK(0, "autodel off");
    OK(0, "un");
    play_run(s, 1);
    T_EQ_INT(sbx_sim_at(s, 0)->st, SBX_ST_FINAL);
    T_EQ_STR(sbx_sim_at(s, 0)->todo, play_text("%s, %s, %s", TE(sweatbox_todo_full_stop), play_text(TE(sweatbox_remark_exit_at), "B7"),
                                               play_text(TE(sweatbox_remark_then_taxi), "@101")));
    T_EQ_STR(play_heard, "");
    {
        const uint32_t id = sbx_sim_at(s, 0)->id;
        int i;
        for (i = 0; i < 5 * 1500 && play_at(s, id)->st != SBX_ST_PARKED; i++) {
            if (play_at(s, id)->st == SBX_ST_HOLD_SHORT)
                OK(id, "res");
            play_step(s);
        }
        T_EQ_INT(play_at(s, id)->st, SBX_ST_PARKED);
        T_EQ_STR(play_at(s, id)->on, "101");
    }
    sbx_sim_free(s);
}

static void test_pieces(void)
{
    sbx_sim *s = play_start(5), *t = play_start(5), *u;
    unsigned asked = 0;
    int i, calls;

    T_CASE("the first commands of a scenario are work for the step, also while paused");
    T_EQ_INT(add(s, SCENARIO), 4);
    T_EQ_INT(sbx_sim_due(s), 6);
    T_EQ_STR(sbx_sim_at(s, 0)->remarks, "");
    for (calls = 1; sbx_sim_step_some(s, stop_now, &asked) == 0; calls++)
        T_EQ_INT(sbx_sim_due(s), 6 - calls);
    T_EQ_INT(calls, 7);
    T_EQ_INT(asked, 6);
    T_EQ_INT(sbx_sim_due(s), 0);
    T_EQ_INT(s->st.ms, 0);
    T_ASSERT(s->st.paused); /* `un` in a scenario does not begin it */
    T_EQ_STR(sbx_sim_at(s, 0)->remarks, "first");
    T_EQ_INT(sbx_sim_at(s, 1)->squawk, 4322);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_notice_later), "taxi nowhere", "%s")));
    T_ASSERT(strstr(play_heard, "4321") == NULL); /* only what went wrong is told */
    T_EQ_INT(sbx_sim_step_some(s, stop_now, &asked), 1);
    T_EQ_INT(asked, 6);
    sbx_sim_free(s);

    T_CASE("however it is cut, it comes out the same");
    s = play_start(5);
    add(s, SCENARIO);
    add(t, SCENARIO);
    sbx_sim_step(s);
    while (!sbx_sim_step_some(t, stop_now, &asked)) {
        u = again(t); /* and saved anywhere */
        SAME(t, u);
        sbx_sim_free(t);
        t = u;
    }
    SAME(s, t);
    for (i = 0; i < 100; i++) {
        if (i == 50)
            T_ASSERT(s->st.paused); /* EIN3 did that */
        if (i == 60 || i == 0) {
            sbx_sim_set_paused(s, 0);
            sbx_sim_set_paused(t, 0);
        }
        sbx_sim_step(s);
        while (!sbx_sim_step_some(t, stop_now, &asked)) {
            u = again(t);
            sbx_sim_free(t);
            t = u;
        }
        if (s->st.ms % 1000u == 0)
            SAME(s, t);
    }
    T_EQ_INT(sbx_sim_count(s), 3);
    T_EQ_STR(sbx_sim_at(s, 1)->remarks, "later");
    T_EQ_INT(sbx_sim_at(s, 2)->squawk, 4323);
    sbx_sim_free(s);
    sbx_sim_free(t);

    T_CASE("an operator's command comes after the first ones of its aircraft");
    s = play_start(5);
    add(s, SCENARIO);
    OK(sbx_sim_at(s, 0)->id, "remarks mine");
    T_EQ_STR(sbx_sim_at(s, 0)->remarks, "mine");
    T_EQ_INT(sbx_sim_at(s, 0)->squawk, 4321);
    T_EQ_INT(sbx_sim_due(s), 3); /* those of the other one */
    sbx_sim_step(s);
    T_EQ_STR(sbx_sim_at(s, 0)->remarks, "mine");

    T_CASE("back in time from the middle of a step");
    OK(0, "un");
    play_run(s, 12.0);
    OK(0, "un"); /* EIN3 stopped it */
    play_run(s, 12.0);
    OK(sbx_sim_at(s, 0)->id, "in 1 remarks x");
    OK(sbx_sim_at(s, 0)->id, "in 1 remarks y");
    for (i = 0; i < 6 && sbx_sim_step_some(s, stop_now, &asked); i++) {} /* one of the two is done */
    T_ASSERT(s->st.open);
    T_ASSERT(sbx_sim_rewind(s, 10) > 0);
    T_ASSERT(!s->st.open && s->st.ms % 10000u == 0);
    sbx_sim_free(s);
}

/* More aircraft than are worked out at once: the others come as work for the
 * step, and are the same as if they had been first. */
static void test_many(void)
{
    enum { N = 400 };
    sbx_sim *s = play_start(5), *t;
    sbx_issues is;
    sbx_air air, back;
    buf b;
    unsigned asked = 0;
    size_t i, late;
    T_CASE("a scenario with many aircraft");
    buf_init(&b, 1u << 20);
    buf_puts(&b, "{\"format\": \"openfsd scenario\", \"version\": 1, \"airport\": \"EIDW\", \"aircraft\": [\n");
    for (i = 0; i < N; i++) {
        static const char *const at[] = {
            "{\"position\": [53.5, -6.2], \"altitude\": 4321, \"heading\": 77, \"speed\": 211}",
            "{\"position\": [53.45, -6.2], \"heading\": 77}",
            "{\"radial\": 90, \"distance\": 12, \"altitude\": 3000}",
            "{\"stand\": \"nowhere\"}",
            "{\"final\": \"28L\", \"distance\": 7}"
        };
        char line[300];
        snprintf(line, sizeof line, "%s{\"callsign\": \"MNY%zu\", \"type\": \"A320\", \"at\": %s, \"do\": [\"sq %04zu\"]}", i > 0 ? ",\n" : "", i,
                 at[i % 5u], i % 8u + i / 8u % 8u * 10u + i / 64u * 100u);
        buf_puts(&b, line);
    }
    buf_puts(&b, "]}\n");
    buf_putc(&b, '\0');
    sbx_issues_init(&is);
    T_EQ_INT(sbx_scenario_read(slice_make(b.p, b.len - 1u), &air, &is, NULL), 0);
    T_EQ_INT(is.errors, 0);
    T_EQ_INT(air.n, N);
    (void)sbx_sim_add_scenario(s, &air, &is);
    late = sbx_sim_waiting(s, NULL);
    T_ASSERT(late > 20 && sbx_sim_count(s) > 20);
    T_ASSERT(strstr(play_heard, "nowhere") == NULL && is.errors > 5); /* at once: an issue */
    sbx_issues_free(&is);
    t = again(s);
    SAME(s, t);
    T_EQ_INT(sbx_sim_to_scenario(s, &back), 0);
    T_EQ_INT(back.n, sbx_sim_count(s) + late);
    for (i = 0; i < back.n; i++)
        T_ASSERT(back.e[i].ac.ncmd == 1 && back.e[i].ac.delay_s == 0);
    sbx_air_free(&back);
    while (!sbx_sim_step_some(t, stop_now, &asked)) {}
    sbx_sim_step(s);
    SAME(s, t);
    T_ASSERT(s->st.ms == 0 && sbx_sim_waiting(s, NULL) == 0);
    T_ASSERT(strstr(play_heard, "nowhere") != NULL); /* later: a notice */
    T_EQ_INT(sbx_sim_count(s), N / 5 * 4);
    for (i = 0; i < sbx_sim_count(s); i++) {
        const sbx_ac *a = sbx_sim_at(s, i);
        int n = 0;
        T_EQ_INT(slice_to_int(slice_cstr(a->callsign + 3), 0, N, &n), 0);
        T_EQ_INT(a->squawk, n % 8 + n / 8 % 8 * 10 + n / 64 * 100);
        if (n % 5 == 0)
            T_ASSERT(a->alt_ft == 4321 && fabs(a->ias_kt - 211) < 1);
        else if (n % 5 == 1)
            T_ASSERT(a->on_ground && a->ias_kt == 0);
        else if (n % 5 == 2)
            T_ASSERT(a->alt_ft == 3000 && a->ias_kt > 100);
        else
            T_ASSERT(!a->on_ground && a->ias_kt > 100);
    }
    sbx_air_free(&air);
    buf_free(&b);
    sbx_sim_free(s);
    sbx_sim_free(t);
}

/* Aircraft still to come, their places worked out or not, saved and loaded. */
static void test_unplaced(void)
{
    static const char TEXT[] =
        "{\"format\": \"openfsd scenario\", \"version\": 1, \"airport\": \"EIDW\", \"aircraft\": [\n"
        "{\"callsign\": \"OPEN1\", \"type\": \"A320\", \"after\": 5, \"at\": {\"position\": [53.45, -6.2], \"heading\": 77}},\n"
        "{\"callsign\": \"GIVEN1\", \"type\": \"A320\", \"after\": 5, \"at\": {\"position\": [53.5, -6.2], \"altitude\": 4321, "
        "\"heading\": 77, \"speed\": 211}},\n"
        "{\"callsign\": \"STAND1\", \"type\": \"A320\", \"after\": 5, \"at\": {\"stand\": \"101\"}}]}\n";
    int placed;
    T_CASE("aircraft still to come, saved and loaded before and after their places are worked out");
    for (placed = 0; placed < 2; placed++) {
        sbx_sim *s = play_start(5), *t;
        sbx_issues is;
        sbx_air air;
        size_t i;
        const sbx_ac *a;
        sbx_issues_init(&is);
        T_EQ_INT(sbx_scenario_read(slice_make(TEXT, sizeof TEXT - 1u), &air, &is, NULL), 0);
        T_EQ_INT(sbx_sim_add_scenario(s, &air, &is), 3);
        T_EQ_INT(is.n, 0);
        sbx_issues_free(&is);
        sbx_air_free(&air);
        T_EQ_INT(sbx_sim_waiting(s, NULL), 3);
        for (i = 0; i < s->st.nw && !placed; i++) { /* as when there are too many to work out at once */
            sbx_acdef *d = &s->st.w[i].def->d;
            if (d->at == SBX_AT_POSITION) {
                d->have_alt = !sbx_acdef_unsaid(d, SBX_AC_UNSAID_ALT);
                d->have_speed = !sbx_acdef_unsaid(d, SBX_AC_UNSAID_SPEED);
            }
            d->resolved = 0;
            d->unsaid &= ~SBX_AC_WORKED_OUT;
        }
        t = again(s);
        SAME(s, t);
        T_EQ_INT(sbx_sim_waiting(t, NULL), 3);
        for (i = 0; i < t->st.nw; i++) {
            const sbx_acdef *d = &t->st.w[i].def->d;
            int open = strcmp(d->callsign, "OPEN1") == 0;
            T_EQ_INT(d->resolved, placed);
            T_EQ_INT((d->unsaid & SBX_AC_WORKED_OUT) != 0, placed); /* never said of a place that is not worked out */
            T_EQ_INT(sbx_acdef_unsaid(d, SBX_AC_UNSAID_ALT) != 0, open);
            T_EQ_INT(sbx_acdef_unsaid(d, SBX_AC_UNSAID_SPEED) != 0, open);
        }
        sbx_sim_set_paused(s, 0);
        sbx_sim_set_paused(t, 0);
        for (i = 0; i < 26; i++) {
            sbx_sim_step(s);
            sbx_sim_step(t);
        }
        SAME(s, t);
        T_EQ_INT(sbx_sim_waiting(t, NULL), 0);
        T_EQ_INT(sbx_sim_count(t), 3);
        for (i = 0; i < sbx_sim_count(t); i++) {
            a = sbx_sim_at(t, i);
            if (strcmp(a->callsign, "GIVEN1") == 0)
                T_ASSERT(!a->on_ground && fabs(a->alt_ft - 4321) < 50 && fabs(a->ias_kt - 211) < 15);
            else
                T_ASSERT(a->on_ground && a->gs_kt == 0 && a->alt_ft == t->f->apt.field_ft);
        }
        sbx_sim_free(s);
        sbx_sim_free(t);
    }
}

/* Aircraft that come later, with all the commands there can be. */
static void test_waiting(void)
{
    sbx_sim *s = play_start(5);
    sbx_air air;
    sbx_air_entry e;
    sbx_issues is;
    char line[SBX_LINE_MAX + 1];
    size_t i, n = 0, text = 0;
    int rc;
    T_CASE("what waits has a limit in bytes too");
    memset(line, 'x', sizeof line);
    memcpy(line, "remarks ", 8);
    line[SBX_LINE_MAX] = '\0';
    sbx_air_init(&air);
    memset(&e, 0, sizeof e);
    e.is_ac = 1;
    sbx_acdef_init(&e.ac);
    snprintf(e.ac.type, sizeof e.ac.type, "A320");
    snprintf(e.ac.at_name, sizeof e.ac.at_name, "101");
    e.ac.at = SBX_AT_PARKING;
    e.ac.delay_s = 1000;
    for (i = 0; i < SBX_AIR_MAX_DO; i++)
        e.ac.cmd[i] = line;
    e.ac.ncmd = SBX_AIR_MAX_DO;
    air.e = &e;
    air.n = 1;
    do {
        snprintf(e.ac.callsign, sizeof e.ac.callsign, "W%zu", n);
        sbx_issues_init(&is);
        rc = sbx_sim_add_scenario(s, &air, &is);
        if (rc == 0)
            T_ASSERT(is.n == 1 && strcmp(is.v[0].text, TE(sweatbox_scenario_too_many_commands)) == 0);
        sbx_issues_free(&is);
        n += rc == 1;
    } while (rc == 1 && n < SBX_AIR_MAX_ENTRIES);
    T_EQ_INT(sbx_sim_waiting(s, NULL), n);
    for (i = 0; i < s->st.nw; i++)
        text += waitdef_text(s->st.w[i].def);
    T_ASSERT(text <= WAIT_TEXT_MAX && text > WAIT_TEXT_MAX - SBX_AIR_MAX_DO * SBX_LINE_MAX);
    e.ac.ncmd = 0; /* one without commands still fits */
    snprintf(e.ac.callsign, sizeof e.ac.callsign, "WLAST");
    sbx_issues_init(&is);
    T_EQ_INT(sbx_sim_add_scenario(s, &air, &is), 1);
    sbx_issues_free(&is);
    sbx_sim_free(s);
}

/* ---- the end of time --------------------------------------------------------------- */

static void test_old(void)
{
    sbx_sim *s = play_start(5), *t;
    int i;
    T_CASE("a session that has run for as long as one can");
    (void)play_add(s, "i s j @101");
    s->st.ms = MS_MAX - 400u;
    NO(0, "skip 1", TE(sweatbox_refused_too_old));
    OK(0, "un");
    play_heard[0] = '\0';
    for (i = 0; i < 10; i++)
        sbx_sim_step(s);
    T_ASSERT(s->st.ms == MS_MAX && s->st.paused);
    T_EQ_STR(play_heard, play_text("%s\n", TE(sweatbox_refused_too_old))); /* said once */
    NO(0, "un", TE(sweatbox_refused_too_old));
    t = again(s); /* it can still be saved and loaded */
    SAME(s, t);
    sbx_sim_free(s);
    sbx_sim_free(t);
}

/* A session made by hand, with ids that leave no room for more aircraft. */
static void test_ids(void)
{
    sbx_sim *s = play_start(5), *t, *u;
    uint32_t a, b;
    T_CASE("ids near the limit become small ones");
    a = play_add(s, "v s p @GA2 C152");
    b = play_add(s, "v s p @GA1 C172");
    OK(b, "taxi g1 m f b b7 28l cross 16");
    OK(b, "in 60 remarks later");
    T_ASSERT(a == 1 && b == 2 && s->st.n == 2 && s->st.nl == 1);
    s->st.a[0].pub.id = 999999998u;
    s->st.a[1].pub.id = s->st.l[0].id = 999999999u;
    s->st.a[1].behind = s->st.a[1].pass[0] = 999999998u;
    s->next_id = 1000000000u;
    t = again(s);
    T_ASSERT(t->st.n == 2 && t->st.a[0].pub.id == 1 && t->st.a[1].pub.id == 2 && t->next_id == 3);
    T_ASSERT(t->st.a[1].behind == 1 && t->st.a[1].pass[0] == 1 && t->st.a[1].pass[1] == 0 && t->st.a[0].behind == 0);
    T_ASSERT(t->st.nl == 1 && t->st.l[0].id == 2);
    T_EQ_INT(play_add(t, "v s p @GA3 C172"), 3);
    u = again(t);
    SAME(t, u);
    sbx_sim_free(s);
    sbx_sim_free(t);
    sbx_sim_free(u);
}

/* ---- airports that cost too much ----------------------------------------------- */

/* Taxiways A and B in so many parts, all over a square of `wide` 1/100000
 * degrees: from anywhere to anywhere, or (piece) short pieces of 100 ft. */
static void tangle(sbx_apt *a, int parts, int points, unsigned wide, int piece)
{
    int i, k;
    unsigned x = 7;
    sbx_surface *s;
    sbx_apt_init(a);
    snprintf(a->icao, sizeof a->icao, "ZZZZ");
    for (i = -2; i < parts; i++) {
        sbx_pt from = {1.0, 1.1};
        s = i == -2 ? sbx_apt_add(a, SBX_RUNWAY, "09", "27") : i == -1 ? sbx_apt_add(a, SBX_PARKING, "P", "")
                                                                : sbx_apt_add(a, SBX_TAXIWAY, i % 2 ? "B" : "A", "");
        T_ASSERT(s != NULL);
        if (s == NULL)
            return;
        s->npt = s->cappt = i == -2 ? 2u : i == -1 ? 1u : (size_t)points;
        s->pt = calloc(s->npt, sizeof *s->pt);
        for (k = 0; (size_t)k < s->npt; k++) {
            sbx_pt *q = &s->pt[k];
            x = x * 1103515245u + 12345u;
            if (i < 0) {
                q->lat = i == -2 ? 1.0 : 1.0001;
                q->lon = i == -2 ? 1.1 + 0.03 * k : 1.0001;
            } else if (piece && k > 0) {
                q->lat = from.lat + 0.00003 * k;
                q->lon = from.lon + (k % 2 ? 0.0003 : 0.0);
            } else {
                q->lat = 1.0 + 1e-5 * (double)((x >> 8) % wide);
                q->lon = 1.0 + 1e-5 * (double)((x >> 18) % wide);
                from = *q;
            }
        }
    }
}

/* Does a reader take it? */
static int readable(const sbx_apt *a)
{
    sbx_apt back;
    sbx_issues is;
    buf b;
    size_t i;
    int rc, too_much = 0;
    buf_init(&b, 1u << 23);
    buf_puts(&b, "icao=ZZZZ\n");
    for (i = 0; i < a->ns; i++) {
        const sbx_surface *s = &a->s[i];
        char line[80];
        size_t k;
        snprintf(line, sizeof line, "[%s %s%s%s]\n", s->kind == SBX_RUNWAY ? "RUNWAY" : s->kind == SBX_PARKING ? "PARKING" : "TAXIWAY",
                 s->name, s->name2[0] ? "/" : "", s->name2);
        buf_puts(&b, line);
        for (k = 0; k < s->npt; k++) {
            snprintf(line, sizeof line, "%.5f %.5f\n", s->pt[k].lat, s->pt[k].lon);
            buf_puts(&b, line);
        }
    }
    T_ASSERT(!b.err);
    sbx_issues_init(&is);
    rc = sbx_apt_read(buf_slice(&b), &back, &is);
    for (i = 0; i < is.n; i++)
        too_much |= is.v[i].code == SBX_I_TOO_MUCH;
    T_ASSERT((rc != 0) == too_much);
    if (rc == 0)
        sbx_apt_free(&back);
    sbx_issues_free(&is);
    buf_free(&b);
    return rc == 0;
}

static sbx_sim *start_on(const sbx_apt *a, char *err, size_t cap)
{
    sbx_sim_config cfg;
    sbx_sim *s;
    memset(&cfg, 0, sizeof cfg);
    cfg.say = play_hear;
    s = sbx_sim_new(&cfg);
    err[0] = '\0';
    if (sbx_sim_set_airport(s, a, err, cap) != 0) {
        sbx_sim_free(s);
        s = NULL;
    }
    play_heard[0] = '\0';
    return s;
}

static void test_airports(void)
{
    static const char TOO_MANY[] = TE(sweatbox_load_too_much);
    char err[200];
    sbx_sim *s;
    sbx_apt a;
    int i;
    T_CASE("an airport with too many points, or too many that meet, is not taken: no reader does, nor the simulation");
    for (i = 0; i < 2; i++) {
        if (i == 0)
            tangle(&a, 11, 2000, 60000, 0);
        else
            tangle(&a, 120, 30, 300, 0);
        T_ASSERT(!readable(&a));
        T_ASSERT(start_on(&a, err, sizeof err) == NULL); /* as an editor has it, that no reader has seen */
        T_EQ_STR(err, TOO_MANY);
        sbx_apt_free(&a);
    }

    /* The worst that a reader takes, of 550 such airports with up to 10,000
     * points: 400 pieces of two taxiways on one spot, where one command reaches
     * the limit. That is 3.3 ms on an Apple M4 Pro. */
    T_CASE("a way that takes too long to work out is refused, and costs no more than the limit");
    tangle(&a, 400, 2, 200, 1);
    T_ASSERT(readable(&a));
    s = start_on(&a, err, sizeof err);
    sbx_apt_free(&a);
    T_EQ_STR(err, "");
    if (s != NULL) {
        uint32_t id = play_add(s, "i s j @P");
        char line[SBX_LINE_MAX + 1] = "taxi";
        size_t n = 4, k;
        while (n < 4u + 95u * 2u)
            n += (size_t)snprintf(line + n, sizeof line - n, "%s", n % 4u ? " B" : " A");
        NO(id, line, TE(sweatbox_route_work));
        T_ASSERT(s->work <= 0 && s->work > -WAY_WORK_MAX / 8);
        T_CASE("first commands that take long make an operator's wait");
        for (k = 0; k < 16; k++)
            T_EQ_INT(sim_later(s, id, s->st.ms, line, 1), 0);
        T_EQ_INT(sim_later(s, id, s->st.ms, line, 1), -1);
        NO(id, "remarks x", TE(sweatbox_refused_first_commands));
        T_EQ_INT(sbx_sim_due(s), 15); /* one was done */
        sbx_sim_step(s);
        T_EQ_INT(sbx_sim_due(s), 0);
        OK(id, "remarks x");
    }
    sbx_sim_free(s);
}

/* ---- the past --------------------------------------------------------------------- */

static size_t counted(const sbx_sim *s)
{
    size_t i, n = 0;
    for (i = 0; i < s->nsnap; i++)
        n += s->ring[(s->snap0 + i) % SNAPS].bytes;
    return n;
}

static void test_past(void)
{
    sbx_sim_config cfg;
    sbx_sim *s;
    sbx_apt a;
    uint32_t id;
    char err[200], line[80];
    size_t i, all;
    T_CASE("the past has a limit in bytes: the oldest goes first");
    play_airport(EIDW, &a);
    for (i = 0; i < 2; i++) {
        memset(&cfg, 0, sizeof cfg);
        cfg.say = play_hear;
        cfg.history_bytes = i == 0 ? 0 : 30000u;
        s = sbx_sim_new(&cfg);
        T_EQ_INT(sbx_sim_set_airport(s, &a, err, sizeof err), 0);
        id = play_add(s, "i m j @101");
        OK(id, "taxi b2 b");
        for (all = 0; all < 100; all++) {
            snprintf(line, sizeof line, "in %zu remarks %zu", 100u + all, all);
            OK(id, line);
        }
        OK(0, "un");
        for (all = 0; all < 2000; all++) {
            sbx_sim_step(s);
            T_ASSERT(s->nsnap >= 1 && (s->past <= s->cfg.history_bytes || s->nsnap == 1));
            T_ASSERT(s->past >= counted(s));
        }
        if (i == 0)
            T_EQ_INT(s->nsnap, 40);
        else
            T_ASSERT(s->nsnap > 1 && s->nsnap < 40);
        T_EQ_INT(sbx_sim_rewind(s, 10), 10);
        T_EQ_INT(s->st.ms, 390000);
        while (s->nsnap > 1 && sbx_sim_rewind(s, 60) > 0) {}
        sbx_sim_delete_all(s);
        T_EQ_INT(sbx_sim_set_airport(s, &a, err, sizeof err), 0);
        T_EQ_INT(s->past, 0); /* nothing is counted that is not there */
        sbx_sim_free(s);
    }
    sbx_apt_free(&a);
}

/* ---- what comes from outside -------------------------------------------------------- */

static void test_names(void)
{
    static const char *const v[] = {"SERVER", "CLIENT", "FP", "SERVERS", "FPX", "server", "EIN1", "A", "AB", "", "A B", "EI-ABC", "A_1",
                                    "ABCDEFGHIJ", "ABCDEFGHIJK", "ABCDEFGHIJKL", "ABCDEFGHIJKLM", "ABCDEFGHIJKLMNOPQ", "\xc3\x89IN", "A:B", "*A", "@AB"};
    char cs[24];
    size_t i;
    unsigned k;
    sbx_sim *s = play_start(1);
    uint32_t id = play_add(s, "i m j @101");
    T_CASE("a callsign is one that a login could have");
    for (i = 0; i < sizeof v / sizeof v[0]; i++)
        if (callsign_form(v[i]) != v2_label_valid(slice_cstr(v[i])))
            t_fail(__FILE__, __LINE__, "\"%s\": %d, and at a login %d", v[i], callsign_form(v[i]), v2_label_valid(slice_cstr(v[i])));
    for (k = 1; k < 256; k++) {
        snprintf(cs, sizeof cs, "AB%c", (int)k);
        T_EQ_INT(callsign_form(cs), v2_label_valid(slice_cstr(cs)));
    }
    NO(id, "rename SERVER", "");
    NO(id, "rename client", "");
    NO(id, "rename FP", "");
    OK(id, "rename FPX");
    sbx_sim_free(s);
}

static void is_text(void *ctx, const char *line)
{
    (void)ctx;
    T_ASSERT(v2_text_valid(slice_cstr(line)));
}

static void test_round_trip(void)
{
    static const char E4[] = "\xf0\x9f\x9b\xa9"; /* four bytes */
    sbx_sim *s = play_start(1), *t;
    uint32_t id = play_add(s, "i m j @101");
    char text[600];
    size_t i;
    T_CASE("an altitude that nobody flies");
    T_ASSERT(sbx_sim_amend(s, id, NULL, NULL, NULL, 9999900, 'I', NULL, NULL) >= 0);
    T_EQ_INT(sbx_sim_get(s, id)->cruise_ft, 100000);
    T_ASSERT(sbx_sim_amend(s, id, NULL, NULL, NULL, INT_MAX, 'X', NULL, NULL) >= 0);
    T_EQ_INT(sbx_sim_get(s, id)->rules, 'I');
    t = again(s);
    SAME(s, t);
    sbx_sim_free(t);

    T_CASE("a text is cut at a character, whatever its length");
    for (i = 0; i < 5; i++) {
        size_t n = i;
        memset(text, 'x', sizeof text);
        for (; n + 5u < sizeof text; n += 4u)
            memcpy(text + n, E4, 4);
        text[n] = '\0';
        T_ASSERT(sbx_sim_amend(s, id, text, text, text, 100, 'I', text, text) >= 0);
        t = again(s);
        SAME(s, t);
        sbx_sim_free(t);
        snprintf(text, sizeof text, "remarks %.*s", (int)i, "xxxxx");
        for (n = strlen(text); n + 5u < 480u; n += 4u)
            memcpy(text + n, E4, 5);
        OK(id, text);
        sbx_sim_command(s, 0, text + 8, is_text, NULL); /* the answer repeats it */
        sbx_sim_command(s, id, "remarks", is_text, NULL);
        sbx_sim_command(s, id, "fp", is_text, NULL);
        t = again(s);
        SAME(s, t);
        sbx_sim_free(t);
    }

    T_CASE("bytes that are no text");
    {
        static const char LATIN[] = "icao=EITT\nfield elevation=1\n[RUNWAY 09/27]\n53 -6\n53 -6.03\n[TAXIWAY \xc9]\n53 -6\n53.01 -6\n";
        sbx_sim_config cfg;
        char err[200];
        buf b;
        memset(&cfg, 0, sizeof cfg);
        t = sbx_sim_new(&cfg);
        T_EQ_INT(sbx_sim_set_airport_file(t, slice_cstr(LATIN), err, sizeof err), 0);
        b = text_of(t);
        T_ASSERT(sbxt_is_text(buf_slice(&b)));
        buf_free(&b);
        sbx_sim_free(again(t));
        sbx_sim_free(t);
    }
    T_ASSERT(sbx_sim_amend(s, id, "A\xff" "3", "\x01\x02", "\xc3", 100, 'I', "a\nb\xed\xa0\x80", "\xc0\x80\x7f") >= 0);
    play_cmd(s, id, "remarks \xff\xfe\t\x01.");
    {
        sbx_sim_config cfg;
        char err[200] = "", *at;
        buf b = text_of(s);
        buf_putc(&b, '\0');
        b.len--;
        at = strstr(b.p, "remarks=");
        T_ASSERT(at != NULL && at[8] == '?');
        memcpy(at + 8, "%E0", 3); /* a byte that is written like this is none either */
        memset(&cfg, 0, sizeof cfg);
        t = sbx_sim_new(&cfg);
        T_EQ_INT(sbx_sim_load(t, buf_slice(&b), err, sizeof err), -1);
        T_ASSERT(play_like(err, TE(sweatbox_load_damaged)) && strstr(err, " aircraft remarks ") != NULL);
        sbx_sim_free(t);
        buf_free(&b);
    }
    t = again(s);
    SAME(s, t);
    sbx_sim_free(t);
    sbx_sim_free(s);
}

static void test_wild_scenario(void)
{
    sbx_sim *s = play_start(1), *t;
    sbx_air air;
    sbx_air_entry e[4];
    sbx_issues is;
    char one[] = "remarks \xff\xc3", two[] = "sq 1\n2";
    T_CASE("a scenario with numbers and texts of any kind");
    sbx_air_init(&air);
    memset(e, 0, sizeof e);
    e[0].is_ac = 1;
    sbx_acdef_init(&e[0].ac);
    snprintf(e[0].ac.callsign, sizeof e[0].ac.callsign, "EIN1");
    snprintf(e[0].ac.type, sizeof e[0].ac.type, "A320");
    snprintf(e[0].ac.remarks, sizeof e[0].ac.remarks, "\xff\x01\n");
    snprintf(e[0].ac.at_name, sizeof e[0].ac.at_name, "101");
    e[0].ac.at = SBX_AT_PARKING;
    e[0].ac.cruise_ft = 9999900;
    e[0].ac.squawk = 9999;
    e[0].ac.engine = 'x';
    e[0].ac.rules = '\n';
    e[0].ac.mode = 7;
    e[0].ac.cmd[0] = one;
    e[0].ac.cmd[1] = two;
    e[0].ac.ncmd = 2;
    e[1] = e[0];
    e[1].ac.callsign[3] = '2';
    e[1].ac.delay_s = INT_MAX;
    e[2] = e[0];
    e[2].ac.callsign[3] = '3';
    e[2].ac.at = SBX_AT_RADIAL;
    e[2].ac.at_nm = 1e300;
    e[2].ac.at_bearing = -1e300;
    e[2].ac.alt_ft = INFINITY;
    e[2].ac.have_alt = 7;
    e[3] = e[2];
    e[3].ac.callsign[3] = '4';
    e[3].ac.at = 99;
    e[3].ac.pos.lat = -NAN;
    e[3].ac.delay_s = 1;
    air.e = e;
    air.n = 4;
    sbx_issues_init(&is);
    T_EQ_INT(sbx_sim_add_scenario(s, &air, &is), 4);
    sbx_issues_free(&is);
    T_EQ_INT(sbx_sim_due(s), 4);
    t = again(s);
    SAME(s, t);
    sbx_sim_step(s);
    sbx_sim_step(t);
    SAME(s, t);
    sbx_sim_free(t);
    sbx_sim_free(s);
}

/* ---- where it is ------------------------------------------------------------------- */

static void test_runway_name(void)
{
    sbx_sim *s = play_start(1);
    uint32_t id = play_add(s, "i m j 28L 4"), other;
    T_CASE("a runway has the name of the direction in use");
    OK(0, "un");
    UNTIL(id, SBX_ST_LANDING, 400);
    T_EQ_STR(play_at(s, id)->on, "28L");
    other = play_add(s, "i m j 10R 9");
    OK(other, "fs");
    sbx_sim_delete(s, id);
    UNTIL(other, SBX_ST_LANDING, 600);
    T_EQ_STR(play_at(s, other)->on, "10R");
    id = play_add(s, "i s p @101");
    OK(id, "moveto 53.42147 -6.27251");
    T_EQ_STR(play_at(s, id)->on, "10R/28L"); /* it only stands there */
    sbx_sim_free(s);
}

void suite_sbx_due(void)
{
    test_pieces();
    test_arrival();
    test_many();
    test_unplaced();
    test_waiting();
    test_old();
    test_ids();
    test_airports();
    test_past();
    test_names();
    test_round_trip();
    test_wild_scenario();
    test_runway_name();
}
