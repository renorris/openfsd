/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What keeps one sweatbox from holding up a server: work that is done in
 * pieces and comes out the same however it is cut, limits for one command,
 * for an airport and for the past, and that whatever got in can be saved and
 * loaded. */
#include <limits.h>
#include <math.h>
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
    T_ASSERT(strstr(play_heard, "taxi nowhere: ") != NULL);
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

/* ---- airports that cost too much ----------------------------------------------- */

/* Taxiways A and B in so many parts, all over a square of `wide` 1/100000 degrees. */
static buf tangle(int parts, int points, unsigned wide)
{
    buf b;
    char line[40];
    int i, k;
    unsigned x = 7;
    buf_init(&b, 1u << 23);
    buf_puts(&b, "icao=ZZZZ\nfield elevation=0\n[RUNWAY 09/27]\n1 1.1\n1 1.13\n[PARKING P]\n1.001 1.001\n");
    for (i = 0; i < parts; i++) {
        buf_puts(&b, i % 2 ? "[TAXIWAY B]\n" : "[TAXIWAY A]\n");
        for (k = 0; k < points; k++) {
            x = x * 1103515245u + 12345u;
            snprintf(line, sizeof line, "1.%05u 1.%05u\n", (x >> 8) % wide, (x >> 18) % wide);
            buf_puts(&b, line);
        }
    }
    return b;
}

static sbx_sim *start_tangle(int parts, int points, unsigned wide, char *err, size_t cap)
{
    sbx_sim_config cfg;
    sbx_sim *s;
    sbx_apt a;
    buf b = tangle(parts, points, wide);
    memset(&cfg, 0, sizeof cfg);
    cfg.say = play_hear;
    s = sbx_sim_new(&cfg);
    err[0] = '\0';
    T_EQ_INT(sbx_apt_read(buf_slice(&b), &a, NULL), 0);
    if (sbx_sim_set_airport(s, &a, err, cap) != 0) {
        sbx_sim_free(s);
        s = NULL;
    }
    sbx_apt_free(&a);
    buf_free(&b);
    play_heard[0] = '\0';
    return s;
}

static void test_airports(void)
{
    static const char TOO_MANY[] = "This airport has more points, or more places where taxiways meet, than can be used.";
    char err[200];
    sbx_sim *s;
    T_CASE("an airport with too many points, or too many that meet, is not taken");
    T_ASSERT(start_tangle(11, 2000, 60000, err, sizeof err) == NULL);
    T_EQ_STR(err, TOO_MANY);
    T_ASSERT(start_tangle(120, 30, 300, err, sizeof err) == NULL);
    T_EQ_STR(err, TOO_MANY);

    T_CASE("a way that takes too long to work out is refused, and costs no more than the limit");
    s = start_tangle(120, 30, 3000, err, sizeof err);
    T_EQ_STR(err, "");
    if (s != NULL) {
        uint32_t id = play_add(s, "i s j @P");
        char line[SBX_LINE_MAX + 1] = "taxi";
        size_t n = 4, i;
        while (n + 5u < sizeof line && n < 4u + 90u * 2u)
            n += (size_t)snprintf(line + n, sizeof line - n, "%s", n % 4u ? " B" : " A");
        NO(id, line, "takes too long to work out");
        T_ASSERT(s->work > -100000);
        T_CASE("first commands that take long make an operator's wait");
        for (i = 0; i < 16; i++)
            T_EQ_INT(sim_later(s, id, s->st.ms, line, 1), 0);
        T_EQ_INT(sim_later(s, id, s->st.ms, line, 1), -1);
        NO(id, "remarks x", "Its first commands are still being carried out. Try again in a moment.");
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
        T_ASSERT(strstr(err, "damaged: aircraft remarks") != NULL);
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
    test_airports();
    test_past();
    test_names();
    test_round_trip();
    test_wild_scenario();
    test_runway_name();
}
