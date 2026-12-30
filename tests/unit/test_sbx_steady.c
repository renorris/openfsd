/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* How well pilots keep a speed (fly_astray in sweatbox/fly.c): exactly with an autothrottle, within 3 knots with an autopilot
 * alone, within 5 by hand and 3 on final, never more than 4 % of the speed, and by a knot in five seconds at most. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/internal.h"

#define N(a) (sizeof(a) / sizeof((a)[0]))
#define MANY 24

typedef struct {
    double off, most, sum, sum2; /* the last, the farthest, and all together */
    double was[25];              /* the last five seconds */
    double jump;                 /* the most in five seconds */
    int n, near;                 /* looks, and those that were near enough */
} pace;

static void look(pace *p, double off, double near)
{
    int at = p->n % 25;
    if (p->n >= 25)
        p->jump = fmax(p->jump, fabs(off - p->was[at]));
    p->was[at] = off;
    p->off = off;
    p->most = fmax(p->most, fabs(off));
    p->sum += off;
    p->sum2 += off * off;
    p->near += fabs(off) <= near;
    p->n++;
}

typedef struct {
    const char *type, *as;       /* as: rules, weight and engine for `add` */
    int kt;
    double most, near;           /* at most, and most of the time */
} kind;

static const kind ALL[] = {
    {"A320", "i l j", 240, 0.0, 0.0}, {"B738", "v l j", 230, 0.0, 0.0}, {"E190", "i l j", 220, 0.0, 0.0}, {"MD82", "i l j", 230, 0.0, 0.0},
    {"AT72", "i l t", 190, 3.0, 2.0}, {"DH8D", "i l t", 210, 3.0, 2.0}, {"CRJ2", "i l j", 230, 3.0, 2.0}, {"C25A", "i s j", 220, 3.0, 2.0},
    {"C172", "i s p", 105, 3.0, 2.0}, {"C172", "v s p", 105, 4.2, 3.0}, {"C150", "v s p", 65, 2.6, 2.6},  {"BE58", "v s p", 150, 5.0, 3.0},
    {"AS50", "v s h", 110, 4.4, 3.0},
};

/* So many of a type, side by side, told a speed. */
static size_t fleet(sbx_sim *s, const kind *k, uint32_t id[MANY])
{
    size_t i;
    for (i = 0; i < MANY; i++) {
        id[i] = play_add(s, play_text("%s -%d 30 %d %s", k->as, 10 + 14 * (int)i, 4000 + 100 * (int)i, k->type));
        T_ASSERT(id[i] != 0);
        OK(id[i], play_text("spd %d", k->kt));
    }
    return i;
}

static void test_bounds(void)
{
    size_t i, j;
    int step;
    for (i = 0; i < N(ALL); i++) {
        const kind *k = &ALL[i];
        sbx_sim *s = play_start(11 + i);
        uint32_t id[MANY];
        pace p[MANY], all;
        double least = 1e9, most = -1e9;
        memset(p, 0, sizeof p);
        memset(&all, 0, sizeof all);
        T_CASE(play_text("%s, %s, %d kt", k->type, k->as, k->kt));
        (void)fleet(s, k, id);
        for (step = 0; step < 5 * 700; step++) {
            sbx_sim_step(s);
            if (step == 5 * 300 || step == 5 * 420) /* also in turns, climbs and descents */
                for (j = 0; j < MANY; j++)
                    OK(id[j], step == 5 * 300 ? "orbit l" : "fph");
            if (step == 5 * 440 || step == 5 * 560)
                for (j = 0; j < MANY; j++)
                    OK(id[j], play_text(step == 5 * 440 ? "cm %d" : "dm %d", 5500));
            for (j = 0; j < MANY && step >= 5 * 100; j++) {
                const sbx_ac *a = play_at(s, id[j]);
                look(&p[j], a->ias_kt - k->kt, k->near + 0.01);
                look(&all, a->ias_kt - k->kt, k->near + 0.01);
            }
        }
        all.jump = 0.0;
        for (j = 0; j < MANY; j++) {
            double mean = p[j].sum / p[j].n;
            all.jump = fmax(all.jump, p[j].jump);
            least = fmin(least, mean);
            most = fmax(most, mean);
        }
        T_ASSERT(all.n == MANY * 5 * 600);
        T_ASSERT(all.most <= k->most + 0.25 && all.jump <= 1.01); /* with an autothrottle not quite nothing while it climbs or descends */
        T_ASSERT(all.near >= 0.9 * all.n);
        T_ASSERT(fabs(all.sum / all.n) <= 0.1 * k->most + 0.01);          /* some fly faster, some slower: together as they should */
        if (k->most > 0.0) {
            T_ASSERT(sqrt(all.sum2 / all.n) > 0.15 * k->most);      /* it can be seen */
            T_ASSERT(most - least > 0.2 * k->most);                 /* and no two pilots are the same */
        }
        if (getenv("STEADY_SAY") != NULL)
            printf("%s %s: most %.2f, near %.3f, mean %.2f, rms %.2f, pilots %.2f..%.2f, in 5 s %.2f\n", k->type, k->as, all.most, (double)all.near / all.n,
                   all.sum / all.n, sqrt(all.sum2 / all.n), least, most, all.jump);
        sbx_sim_free(s);
    }
}

/* "Or less" is never more, "or more" never less, as slowly as it can never slower, and the law is the law. */
static void test_told(void)
{
    static const struct {
        const char *type, *as, *line;
        double least, most;
    } T[] = {
        {"AT72", "i l t", "spd 180-", 0.0, 180.0},     {"AT72", "i l t", "spd 200+", 200.0, 1e9}, {"C172", "v s p", "spd 90-", 0.0, 90.0},
        {"C25A", "i s j", "spd 300", 246.9, 250.0},    {"C172", "v s p", "spd 95+", 95.0, 1e9},
    };
    size_t i, j;
    int step;
    for (i = 0; i < N(T); i++) {
        sbx_sim *s = play_start(5);
        kind k;
        uint32_t id[MANY];
        k.type = T[i].type;
        k.as = T[i].as;
        k.kt = i == 3 ? 240 : 100;
        T_CASE(play_text("%s: %s", T[i].type, T[i].line));
        (void)fleet(s, &k, id);
        for (j = 0; j < MANY; j++)
            OK(id[j], T[i].line);
        for (step = 0; step < 5 * 500; step++) {
            sbx_sim_step(s);
            for (j = 0; j < MANY && step > 5 * 150; j++) {
                double kt = play_at(s, id[j])->ias_kt;
                if (kt < T[i].least - 0.05 || kt > T[i].most + 0.05) {
                    t_fail(__FILE__, __LINE__, "%s %s: %.2f kt", T[i].type, T[i].line, kt);
                    step = 1 << 20;
                    break;
                }
            }
        }
        T_ASSERT(step == 5 * 500);
        sbx_sim_free(s);
    }
    {
        sbx_sim *s = play_start(5);
        uint32_t id[MANY];
        const sbx_type *t = sbx_type_find("C172");
        T_CASE("as slowly as it can, and as fast as it can");
        (void)fleet(s, &ALL[9], id);
        for (j = 0; j < MANY; j++)
            OK(id[j], j % 2 ? "slowest" : "fastest");
        for (step = 0; step < 5 * 400; step++) {
            sbx_sim_step(s);
            for (j = 0; j < MANY && step > 5 * 200; j++) {
                double kt = play_at(s, id[j])->ias_kt, top = air_shown(sim_get(s, id[j]), sbx_type_max_kt(t, play_at(s, id[j])->alt_ft));
                T_ASSERT(j % 2 ? kt >= t->downwind_kt - 0.05 && kt < t->downwind_kt + 3.6 : kt <= top + 0.05 && kt > top - 5.05);
            }
        }
        sbx_sim_free(s);
    }
}

/* Into the circuit from far away, around it, and landings: pilots watch the speed on final. */
static void test_final(void)
{
    unsigned seed;
    int looks = 0, down = 0;
    double most = 0.0, around = 0.0;
    T_CASE("closer on final than around the circuit");
    for (seed = 1; seed <= 6; seed++) {
        sbx_sim *s = play_start(seed);
        uint32_t id[6];
        double from[6];
        size_t j;
        int step;
        for (j = 0; j < N(id); j++) {
            id[j] = play_add(s, play_text("v s p -%d %d 1500 C172", 200 + 25 * (int)j, 6 + 5 * (int)j));
            OK(id[j], "erd 28L");
            from[j] = play_at(s, id[j])->ias_kt;
        }
        for (step = 0; step < 5 * 1200; step++) {
            sbx_sim_step(s);
            for (j = 0; j < N(id); j++) {
                const ac *c = sim_get(s, id[j]);
                if (c == NULL)
                    continue;
                if (step == 5 * 200 && j == 5) /* a long way at the speed that it had: what it is off by does not add up */
                    T_ASSERT(c->nav == NAV_PATH && fabs(c->pub.ias_kt - from[j]) < 1.0);
                if (!c->pub.on_ground && c->pub.st == SBX_ST_DOWNWIND && !c->pub.cleared_land)
                    (void)play_cmd(s, id[j], "tg");
                if (c->pub.on_ground)
                    down++;
                else if (c->pub.st == SBX_ST_FINAL) {
                    most = fmax(most, fabs(c->off_kt));
                    looks++;
                } else
                    around = fmax(around, fabs(c->off_kt));
            }
        }
        sbx_sim_free(s);
    }
    T_ASSERT(looks > 5000 && down > 0);
    T_ASSERT(most <= 2.6 && around > 3.0 && around <= 5.0); /* C172: 65 kt on final */
}

static void run(sbx_sim *s, double secs)
{
    int i;
    for (i = 0; i < (int)(secs * 5.0); i++)
        sbx_sim_step(s);
}

static void same(sbx_sim *s, sbx_sim *t, const uint32_t id[MANY])
{
    size_t j;
    for (j = 0; j < MANY; j++) {
        const sbx_ac *a = play_at(s, id[j]), *b = play_at(t, id[j]);
        T_ASSERT(a->gs_kt == b->gs_kt && a->alt_ft == b->alt_ft);
        T_ASSERT(sbx_dist_ft(a->pos, b->pos) < 0.01);
    }
}

static void test_same(void)
{
    sbx_sim *s = play_start(21), *t = play_start(21);
    uint32_t id[MANY], other[MANY];
    double then[MANY];
    size_t j;
    buf x;
    char err[200] = "";
    T_CASE("the same session flies the same");
    (void)fleet(s, &ALL[9], id);
    (void)fleet(t, &ALL[9], other);
    T_ASSERT(memcmp(id, other, sizeof id) == 0);
    run(s, 200.0);
    run(t, 200.0);
    same(s, t, id);
    sbx_sim_free(t);
    T_CASE("and after a rewind");
    run(s, 60.0);
    for (j = 0; j < MANY; j++)
        then[j] = play_at(s, id[j])->gs_kt;
    T_EQ_INT(sbx_sim_rewind(s, 60), 60);
    sbx_sim_set_paused(s, 0);
    run(s, 60.0);
    for (j = 0; j < MANY; j++)
        T_ASSERT(play_at(s, id[j])->gs_kt == then[j]);
    T_CASE("and after it was saved and opened");
    buf_init(&x, 1u << 24);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    t = play_start(3);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    T_EQ_STR(err, "");
    buf_free(&x);
    sbx_sim_set_paused(t, 0);
    run(s, 300.0);
    run(t, 300.0);
    same(s, t, id);
    sbx_sim_free(t);
    sbx_sim_free(s);
}

void suite_sbx_steady(void)
{
    test_bounds();
    test_told();
    test_final();
    test_same();
}
