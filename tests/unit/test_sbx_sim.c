/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox's simulation: every command, whole flights, what is refused
 * and why. Random flying is in test_sbx_fly.c. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "sbx_check.h"
#include "suites.h"

#define EIDW "tests/fixtures/sweatbox/EIDW.apt"

static char said[400];       /* the last line a command answered */
static unsigned lines;       /* and how many */
static char heard[4000];     /* what was reported since the last time it was cleared */
static uint32_t radio_khz;
static sbx_check check;

static void on_line(void *ctx, const char *line)
{
    (void)ctx;
    snprintf(said, sizeof said, "%s", line);
    lines++;
}

static void on_say(void *ud, int kind, uint32_t id, uint32_t khz, const char *text)
{
    size_t n = strlen(heard);
    (void)ud;
    (void)id;
    if (kind == SBX_SAY_RADIO)
        radio_khz = khz;
    snprintf(heard + n, sizeof heard - n, "%s\n", text);
}

static int cmd(sbx_sim *s, uint32_t id, const char *line)
{
    said[0] = '\0';
    lines = 0;
    return sbx_sim_command(s, id, line, on_line, NULL);
}

/* Done, or refused with that sentence ("" any). */
#define OK(id, line)                                                             \
    do {                                                                         \
        t_checks++;                                                              \
        if (cmd(s, (id), (line)) != 0)                                           \
            t_fail(__FILE__, __LINE__, "\"%s\" was refused: %s", (line), said);  \
    } while (0)
#define NO(id, line, why)                                                        \
    do {                                                                         \
        t_checks++;                                                              \
        if (cmd(s, (id), (line)) == 0)                                           \
            t_fail(__FILE__, __LINE__, "\"%s\" was done", (line));               \
        else if (lines != 1 || strstr(said, (why)) == NULL)                      \
            t_fail(__FILE__, __LINE__, "\"%s\": \"%s\" (%u lines), want \"%s\"", (line), said, lines, (why)); \
    } while (0)

static void read_airport(const char *file, sbx_apt *a)
{
    FILE *f = fopen(file, "rb");
    static char b[200000];
    size_t n = 0;
    if (f == NULL) {
        t_fail(__FILE__, __LINE__, "cannot open %s", file);
        sbx_apt_init(a);
        return;
    }
    n = fread(b, 1, sizeof b, f);
    fclose(f);
    T_EQ_INT(sbx_apt_read(slice_make(b, n), a, NULL), 0);
}

static sbx_sim *start_on(const sbx_apt *a, uint64_t seed)
{
    sbx_sim_config cfg;
    sbx_sim *s;
    char err[200] = "";
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = seed;
    cfg.say = on_say;
    s = sbx_sim_new(&cfg);
    T_EQ_INT(sbx_sim_set_airport(s, a, err, sizeof err), 0);
    heard[0] = '\0';
    sbx_check_init(&check);
    return s;
}

static sbx_sim *start(uint64_t seed)
{
    sbx_apt a;
    sbx_sim *s;
    read_airport(EIDW, &a);
    s = start_on(&a, seed);
    sbx_apt_free(&a);
    return s;
}

static void step(sbx_sim *s)
{
    unsigned before = check.bad;
    sbx_sim_step(s);
    sbx_check_step(&check, s);
    if (check.bad > 0 && before == 0)
        t_fail(__FILE__, __LINE__, "%s", check.first);
}

static void run(sbx_sim *s, double secs)
{
    int i;
    for (i = 0; i < (int)(secs * 5.0 + 0.5); i++)
        step(s);
}

/* Until it is in that state: 1, or 0 after so many seconds. */
static int until(sbx_sim *s, uint32_t id, int st, double secs)
{
    int i;
    for (i = 0; i < (int)(secs * 5.0); i++) {
        const sbx_ac *c = sbx_sim_get(s, id);
        if (c == NULL)
            return 0;
        if ((int)c->st == st)
            return 1;
        step(s);
    }
    return 0;
}
#define UNTIL(id, state, secs)                                                                             \
    do {                                                                                                   \
        t_checks++;                                                                                        \
        if (!until(s, (id), (state), (secs)))                                                              \
            t_fail(__FILE__, __LINE__, "not \"%s\" within %g s, but \"%s\"", sbx_status_name(state), (double)(secs), \
                   sbx_sim_get(s, (id)) != NULL ? sbx_sim_get(s, (id))->status : "gone");                  \
    } while (0)

/* `add` and which one that was. */
static uint32_t add(sbx_sim *s, const char *args)
{
    char line[200];
    snprintf(line, sizeof line, "add %s", args);
    T_EQ_INT(cmd(s, 0, line), 0);
    return sbx_sim_count(s) > 0 ? sbx_sim_at(s, sbx_sim_count(s) - 1u)->id : 0;
}

static const sbx_ac *at(const sbx_sim *s, uint32_t id)
{
    static const sbx_ac none;
    const sbx_ac *c = sbx_sim_get(s, id);
    return c != NULL ? c : &none;
}

/* ---- the table -------------------------------------------------------------- */

static void test_table(void)
{
    size_t i;
    sbx_sim *s = start(1);
    uint32_t id;
    T_CASE("every command of the table is known");
    id = add(s, "v s p @GA1");
    for (i = 0; i < sbx_cmd_count(); i++) {
        const sbx_cmd *c = sbx_cmd_at(i);
        char word[40];
        const char *p = c->aliases;
        int first = 1;
        if (strcmp(c->name, "del") == 0 || strcmp(c->name, "delall") == 0)
            continue;
        copy_str(word, sizeof word, c->name);
        for (;;) {
            size_t n;
            cmd(s, id, word);
            if (c->flags & SBX_C_DESK) {
                if (strstr(said, "is not a command for the simulation") == NULL)
                    t_fail(__FILE__, __LINE__, "%s: %s", word, said);
            } else if (strstr(said, "Invalid command") != NULL || strstr(said, "not a command") != NULL)
                t_fail(__FILE__, __LINE__, "%s: %s", word, said);
            t_checks++;
            if (first && (c->flags & SBX_C_AIRCRAFT) && !(c->flags & SBX_C_DESK))
                NO(0, word, "needs an aircraft");
            first = 0;
            if (*p == '\0')
                break;
            n = strcspn(p, " ");
            memcpy(word, p, n);
            word[n] = '\0';
            p += n + (p[n] == ' ');
        }
        /* the example is a whole command: the simulation knows all of its words */
        cmd(s, id, c->example);
        if (!(c->flags & SBX_C_DESK) && strstr(said, "Invalid command") != NULL)
            t_fail(__FILE__, __LINE__, "%s: %s", c->example, said);
    }
    NO(id, "fly", "Invalid command: fly");
    NO(id, "", "Invalid command");
    sbx_sim_free(s);
}

/* ---- a whole flight ------------------------------------------------------------ */

static void test_flight(void)
{
    sbx_sim *s = start(3);
    uint32_t id, jet;
    double dist;
    int i;
    rwview rv;
    const ac *c;
    T_CASE("taxi, closed traffic, touch and go, full stop, to a stand");
    id = add(s, "v s p @GA1 C172");
    T_EQ_INT(at(s, id)->st, SBX_ST_PARKED);
    T_EQ_STR(at(s, id)->on, "GA1");
    OK(id, "taxi g1 m f b b7 28l");
    UNTIL(id, SBX_ST_HOLD_SHORT, 600);
    T_EQ_STR(at(s, id)->hold_short, "28L");
    T_ASSERT(strstr(heard, "Holding short of 28L.") != NULL);
    c = sim_get(s, id);
    T_EQ_INT(rw_find(&s->g, "28L", &rv), 0);
    dist = fabs(rw_w(&rv, c->p)) - c->t->length_ft / 2.0;
    T_ASSERT(dist > 60.0 && dist < 400.0); /* the nose, from the middle of the runway */
    NO(id, "res", "departure runway");
    NO(id, "cross 28L", "departure runway");
    OK(id, "pos");
    UNTIL(id, SBX_ST_POSITION, 30);
    run(s, 40);
    c = sim_get(s, id);
    T_ASSERT(c->way == NULL && fabs(rw_w(&rv, c->p)) < 3.0 && fabs(sbx_angle(c->pub.hdg, rv.course)) < 1.0);
    OK(id, "ctomlt");
    UNTIL(id, SBX_ST_TAKEOFF, 5);
    UNTIL(id, SBX_ST_UPWIND, 60);
    T_EQ_INT(at(s, id)->traffic, -1);
    OK(id, "tg");
    UNTIL(id, SBX_ST_CROSSWIND, 200);
    UNTIL(id, SBX_ST_DOWNWIND, 200);
    run(s, 90);
    T_ASSERT(strstr(heard, "Midfield on the downwind, runway 28L.") != NULL);
    T_ASSERT(fabs(at(s, id)->alt_ft - 1200.0) < 20.0);
    UNTIL(id, SBX_ST_BASE, 300);
    UNTIL(id, SBX_ST_FINAL, 200);
    UNTIL(id, SBX_ST_LANDING, 300);
    c = sim_get(s, id);
    T_ASSERT(rw_u(&rv, c->p) - rv.thr > 0.0 && rw_u(&rv, c->p) - rv.thr < 1500.0); /* the touchdown zone */
    UNTIL(id, SBX_ST_UPWIND, 60);
    OK(id, "fs");
    UNTIL(id, SBX_ST_LANDING, 900);
    UNTIL(id, SBX_ST_CLEAR, 200);
    T_ASSERT(strstr(heard, "Clear of runway 28L on B4.") != NULL);
    c = sim_get(s, id);
    T_ASSERT(fabs(rw_w(&rv, c->p)) - c->t->length_ft / 2.0 > 60.0);
    OK(id, "taxi b4 b f m g1 @GA2 hs 16");
    UNTIL(id, SBX_ST_HOLD_SHORT, 400);
    T_EQ_STR(at(s, id)->hold_short, "16");
    OK(id, "cross 34");
    for (i = 0; i < 2000 && sbx_sim_get(s, id) != NULL; i++)
        step(s);
    T_ASSERT(sbx_sim_get(s, id) == NULL); /* deleted at the stand */
    T_ASSERT(strstr(heard, "Deleted: reached parking space GA2.") != NULL);
    {
        sbx_sim_state st;
        sbx_sim_get_state(s, &st);
        T_EQ_INT(st.arrivals, 2);
        T_EQ_INT(st.departures, 2);
    }

    T_CASE("an arrival and a departure on a heading");
    jet = add(s, "i l j 28R 12");
    T_EQ_INT(at(s, jet)->st, SBX_ST_FINAL);
    UNTIL(jet, SBX_ST_LANDING, 500);
    UNTIL(jet, SBX_ST_CLEAR, 200);
    NO(jet, "taxi q 10l", "Q");
    OK(jet, "taxi n4 n n1 10l");
    OK(jet, "cto 250");
    UNTIL(jet, SBX_ST_DEPARTING, 900);
    run(s, 200);
    T_ASSERT(fabs(at(s, jet)->alt_ft - 4000.0) < 30.0);
    T_ASSERT(fabs(sbx_angle(at(s, jet)->hdg, to_true(s, 250.0))) < 1.0);
    sbx_sim_free(s);
}

void suite_sbx_sim(void)
{
    test_table();
    test_flight();
}
