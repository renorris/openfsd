/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The traffic circuit as instructors use it for training: short approaches, and the change to the circuit of another runway from every
 * leg (sweatbox/pattern.c, `msa` and `rwy` in sweatbox/obey.c). */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/internal.h"

static const char *const TYPES[] = {"C172", "BE20", "B738"};

/* In the air, on its way into the left downwind of 28L. */
static uint32_t comes(sbx_sim *s, const char *type)
{
    char add[64];
    uint32_t id;
    snprintf(add, sizeof add, "i l j -120 6 2000 %s", type);
    id = play_add(s, add);
    OK(id, "eld 28l");
    return id;
}

static const ac *of(sbx_sim *s, uint32_t id) { return sim_get(s, id); }

typedef struct {
    double final_ft, agl;    /* so far from the threshold it was on the final, straight, and so high; < 0: never */
    double secs;             /* until it was on the ground */
    int around;              /* it went around by itself */
    char runway[SBX_NAME_MAX + 1]; /* where it landed, "" */
} landing;

/* Until it is on the ground. */
static landing lands(sbx_sim *s, uint32_t id, const char *rw, double most)
{
    landing o = {-1.0, 0.0, 0.0, 0, ""};
    rwview v;
    T_EQ_INT(rw_find(&s->f->g, rw, &v), 0);
    for (; o.secs < most; o.secs += DT) {
        const ac *c;
        play_step(s);
        c = of(s, id);
        if (c == NULL)
            break;
        if (o.final_ft < 0.0 && c->leg == SBX_ST_FINAL && fabs(sbx_angle(air_way(c), v.course)) < 6.0 && fabs(rw_w(&v, c->p)) < 90.0) {
            o.final_ft = v.thr - rw_u(&v, c->p);
            o.agl = c->pub.alt_ft - sim_field(s);
        }
        o.around |= c->going_around;
        if (c->pub.on_ground) {
            copy_str(o.runway, sizeof o.runway, c->pub.runway);
            break;
        }
    }
    return o;
}

static void test_short(void)
{
    size_t i;
    int wind;
    for (i = 0; i < 3; i++)
        for (wind = 0; wind < 2; wind++) {
            /* a trainer turns over the numbers, a jet needs a little more to be steady */
            static const double MOST[] = {900.0, 2200.0, 4200.0};
            landing usual, tight;
            sbx_sim *s = play_start(7);
            uint32_t id = comes(s, TYPES[i]);
            T_CASE("a short approach: one tight turn to a very short final");
            OK(0, wind ? "wind 250/18" : "wind none");
            UNTIL(id, SBX_ST_DOWNWIND, 900);
            T_EQ_INT(play_at(s, id)->circuit, 0);
            T_ASSERT(play_at(s, id)->circuit_nm > 0.4);
            OK(id, "msa");
            play_step(s);
            T_EQ_INT(play_at(s, id)->circuit, SBX_CIRCUIT_SHORT);
            tight = lands(s, id, "28L", 900.0);
            T_EQ_STR(tight.runway, "28L");
            T_ASSERT(!tight.around);
            T_EQ_INT(play_at(s, id)->circuit, 0);
            sbx_sim_free(s);
            s = play_start(7);
            id = comes(s, TYPES[i]);
            OK(0, wind ? "wind 250/18" : "wind none");
            UNTIL(id, SBX_ST_DOWNWIND, 900);
            usual = lands(s, id, "28L", 900.0);
            if (!(tight.final_ft > 0.0 && tight.final_ft < MOST[i] && tight.final_ft < 0.6 * usual.final_ft && tight.secs < usual.secs - 15.0))
                t_fail(__FILE__, __LINE__, "%s, wind %d: a final of %.0f ft from %.0f ft above, %.0f s; usually %.0f ft, %.0f s", TYPES[i], wind,
                       tight.final_ft, tight.agl, tight.secs, usual.final_ft, usual.secs);
            t_checks++;
            sbx_sim_free(s);
        }
}

static void test_short_early(void)
{
    sbx_sim *s = play_start(7);
    uint32_t id = comes(s, "C172");
    landing o;
    T_CASE("a short approach that is told on the way in, and taken back");
    T_ASSERT(play_at(s, id)->st == SBX_ST_FLYING);
    OK(id, "msa");
    play_step(s);
    T_EQ_INT(play_at(s, id)->circuit, SBX_CIRCUIT_SHORT);
    OK(id, "mna");
    play_step(s);
    T_EQ_INT(play_at(s, id)->circuit, 0);
    OK(id, "msa");
    UNTIL(id, SBX_ST_DOWNWIND, 900);
    T_EQ_INT(play_at(s, id)->circuit, SBX_CIRCUIT_SHORT);
    OK(id, "ext"); /* the last word counts */
    play_step(s);
    T_EQ_INT(play_at(s, id)->circuit & SBX_CIRCUIT_EXTENDS, SBX_CIRCUIT_EXTENDS);
    OK(id, "msa");
    play_step(s);
    T_EQ_INT(play_at(s, id)->circuit, SBX_CIRCUIT_SHORT);
    o = lands(s, id, "28L", 900.0);
    T_ASSERT(o.final_ft > 0.0 && o.final_ft < 900.0 && !o.around);
    sbx_sim_free(s);
}

/* The legs from which it is changed. LATE: on downwind, past the threshold. */
enum { UP = 0, CROSS, DOWN, LATE, BASE, FINAL, FROM };
static const char *const NAME[FROM] = {"upwind", "crosswind", "downwind", "late downwind", "base", "final"};

/* On that leg of the left circuit of 28L, which it flies round and round. */
static uint32_t flies(sbx_sim *s, const char *type, int from)
{
    static const int ST[FROM] = {SBX_ST_UPWIND, SBX_ST_CROSSWIND, SBX_ST_DOWNWIND, SBX_ST_DOWNWIND, SBX_ST_BASE, SBX_ST_FINAL};
    uint32_t id = comes(s, type);
    rwview v;
    OK(id, "tg");
    UNTIL(id, SBX_ST_DOWNWIND, 900);
    if (from == UP || from == CROSS)
        UNTIL(id, SBX_ST_UPWIND, 900);
    if (from == LATE) {
        T_EQ_INT(rw_find(&s->f->g, "28L", &v), 0);
        PLAY_WHILE(rw_u(&v, of(s, id)->p) > v.thr - 1200.0, 600) play_step(s);
    }
    UNTIL(id, ST[from], 900);
    play_run(s, from == LATE || from == BASE ? 0.0 : 8.0);
    return id;
}

static void test_other_runway(void)
{
    static const struct {
        const char *line, *rw;
        int side;            /* of the circuit that it flies then, 0: what fits */
    } TO[] = {{"rwy 28r", "28R", 1}, {"rwy 28r left", "28R", -1}, {"rwy 16", "16", 0}, {"rwy 34 right", "34", 1}, {"rwy 10r", "10R", 0}, {"rwy 28l right", "28L", 1}};
    size_t i, k;
    int from;
    for (i = 0; i < 3; i++)
        for (from = 0; from < FROM; from++)
            for (k = 0; k < sizeof TO / sizeof TO[0]; k++) {
                sbx_sim *s = play_start(11);
                uint32_t id = flies(s, TYPES[i], from);
                landing o;
                char what[80];
                snprintf(what, sizeof what, "%s on %s: %s", TYPES[i], NAME[from], TO[k].line);
                T_CASE(what);
                if (play_cmd(s, id, TO[k].line) != 0) { /* only low, and for another direction */
                    T_ASSERT(from == FINAL && strcmp(play_said, TE(sweatbox_refused_rwy_low)) == 0);
                    sbx_sim_free(s);
                    continue;
                }
                T_EQ_INT(of(s, id)->pub.landing, SBX_LAND_TOUCH_GO);
                T_ASSERT(of(s, id)->pub.traffic != 0 && (TO[k].side == 0 || of(s, id)->pub.traffic == TO[k].side));
                o = lands(s, id, TO[k].rw, 1500.0);
                if (strcmp(o.runway, TO[k].rw) != 0 || o.around)
                    t_fail(__FILE__, __LINE__, "%s: landed on \"%s\" after %.0f s%s, \"%s\"", what, o.runway, o.secs, o.around ? ", went around" : "",
                           play_at(s, id)->status);
                t_checks++;
                sbx_sim_free(s);
            }
}

static void test_told_wrong(void)
{
    sbx_sim *s = play_start(11);
    uint32_t id = flies(s, "C172", DOWN);
    T_CASE("another runway in the circuit: what is refused");
    NO(id, "rwy 28l", play_text(TE(sweatbox_refused_rwy_circuit), "28L"));
    NO(id, "rwy 28l left", play_text(TE(sweatbox_refused_rwy_circuit), "28L"));
    NO(id, "rwy 05", play_text(TE(sweatbox_refused_runway), "05"));
    NO(id, "rwy 28r up", "");
    T_ASSERT(of(s, id)->pub.traffic == -1);
    T_EQ_STR(play_at(s, id)->runway, "28L");
    OK(id, "change runway 28R make right traffic");
    play_step(s);
    T_EQ_STR(play_at(s, id)->runway, "28R");
    T_EQ_INT(play_at(s, id)->traffic, 1);
    sbx_sim_free(s);
}

void suite_sbx_circuit(void)
{
    test_short();
    test_short_early();
    test_other_runway();
    test_told_wrong();
}
