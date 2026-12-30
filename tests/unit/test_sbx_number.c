/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* "Number two, follow EIN123": an aircraft in the circuit lands behind another one (src/sweatbox/numbertwo.c). */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "crypto_util.h"
#include "nav_world.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/internal.h"

static uint64_t dice;
static unsigned rnd(unsigned n)
{
    dice ^= dice << 13;
    dice ^= dice >> 7;
    dice ^= dice << 17;
    return (unsigned)((dice >> 11) % n);
}

static const char *name_of(sbx_sim *s, uint32_t id) { return play_at(s, id)->callsign; }

/* "follow" and its callsign. */
static const char *after(sbx_sim *s, uint32_t id)
{
    static char line[40];
    snprintf(line, sizeof line, "follow %s", name_of(s, id));
    return line;
}

/* A new one on its way into the circuit, from so many miles out on the final. */
static uint32_t joins(sbx_sim *s, const char *add, const char *enter)
{
    uint32_t id = play_add(s, add);
    OK(id, enter);
    return id;
}

/* One on right downwind to 28L, abeam the threshold. */
static uint32_t on_downwind(sbx_sim *s, const char *add)
{
    uint32_t id = joins(s, add, "erd 28l");
    rwview rv;
    int i;
    T_ASSERT(rw_find(&s->f->g, "28L", &rv) == 0);
    for (i = 0; i < 4000 && !(play_at(s, id)->st == SBX_ST_DOWNWIND && rw_u(&rv, sim_get(s, id)->p) < rv.thr + 500.0); i++)
        play_step(s);
    T_EQ_INT(play_at(s, id)->st, SBX_ST_DOWNWIND);
    return id;
}

static double miles(sbx_sim *s, uint32_t a, uint32_t b) { return sbx_dist_nm(play_at(s, a)->pos, play_at(s, b)->pos); }

/* Until a has landed: the least miles to b while both are on base or final, and b is still in the air. */
static double nearest(sbx_sim *s, uint32_t a, uint32_t b)
{
    double least = 99.0;
    int i;
    for (i = 0; i < 9000 && sbx_sim_get(s, a) != NULL && !play_at(s, a)->on_ground; i++) {
        const sbx_ac *x = play_at(s, a), *y = sbx_sim_get(s, b);
        if (y != NULL && !y->on_ground && x->st >= SBX_ST_BASE && x->st <= SBX_ST_FINAL && y->st >= SBX_ST_BASE && y->st <= SBX_ST_FINAL)
            least = fmin(least, miles(s, a, b));
        play_step(s);
    }
    T_ASSERT(sbx_sim_get(s, a) != NULL && play_at(s, a)->on_ground);
    return least;
}

/* Until it turns base: how many miles past its usual place. */
static double turns_base(sbx_sim *s, uint32_t id, double secs)
{
    const ac *c = sim_get(s, id);
    double usual = c->u_base, u = 0.0;
    rwview rv;
    int i, n = (int)(secs / DT);
    T_ASSERT(rw_find(&s->f->g, "28L", &rv) == 0);
    for (i = 0; i < n && play_at(s, id)->st == SBX_ST_DOWNWIND; i++) {
        u = rw_u(&rv, sim_get(s, id)->p);
        play_step(s);
    }
    T_EQ_INT(play_at(s, id)->st, SBX_ST_BASE);
    return (usual - u) / NM_FT;
}

static void test_behind_final(void)
{
    static const struct {
        const char *me, *other;
        double past, least; /* so far past its base turn at least, and so near on final at the most */
    } T[] = {{"add v s p 28l 4 C172", "add i l j 28l 7 A320", 0.4, 1.5}, {"add v s p 28l 4 C172", "add i h j 28l 7 B77W", 1.0, 2.0},
             {"add v s p 28l 4 C172", "add v s p 28l 4 C172", 0.0, 1.0}, {"add v m t 28l 4 AT76", "add v s p 28l 3 C172", 0.0, 1.5}};
    size_t i;
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        sbx_sim *s = play_start(5 + i);
        uint32_t a, b;
        double past, usual;
        T_CASE(T[i].other);
        a = on_downwind(s, T[i].me + 4);
        b = play_add(s, T[i].other + 4);
        usual = sim_get(s, a)->hold_alt;
        OK(a, after(s, b));
        T_EQ_INT((long long)play_lines, 0);
        T_EQ_STR(play_at(s, a)->status, play_text("%s, %s", play_text(TE(sweatbox_status_right_downwind), "28L"), play_text(TE(sweatbox_remark_lands_behind), name_of(s, b))));
        T_EQ_STR(play_at(s, a)->behind, name_of(s, b));
        T_EQ_INT(play_at(s, a)->waits, SBX_WAITS_NO);
        play_heard[0] = '\0';
        past = turns_base(s, a, 600);
        if (past < T[i].past)
            t_fail(__FILE__, __LINE__, "%s behind %s turned base %.1f miles past its usual place", T[i].me, T[i].other, past);
        T_ASSERT(past < 5.0);
        T_ASSERT(play_at(s, a)->alt_ft > usual - 400.0); /* it stayed up until then */
        past = nearest(s, a, b);
        if (past < T[i].least)
            t_fail(__FILE__, __LINE__, "%s came as near as %.2f miles to %s", T[i].me, past, T[i].other);
        T_ASSERT(play_at(s, b)->on_ground); /* that one was first */
        T_ASSERT(play_at(s, b)->st != SBX_ST_LANDING);
        T_ASSERT(!play_was_heard(play_text(TE(sweatbox_report_after_away), name_of(s, b)))); /* it says nothing about that */
        T_ASSERT(sim_get(s, a)->after == 0);
        T_EQ_STR(play_at(s, a)->behind, "");
        sbx_sim_free(s);
    }
}

/* Without it the two come down together. */
static void test_without(void)
{
    sbx_sim *s = play_start(5);
    uint32_t a = on_downwind(s, "v s p 28l 4 C172"), b = play_add(s, "i l j 28l 5 A320");
    T_CASE("without it they come down together");
    T_ASSERT(nearest(s, a, b) < 1.0 || !play_at(s, b)->on_ground);
    sbx_sim_free(s);
}

static void test_instruments(void)
{
    sbx_apt apt;
    sbx_sim *s;
    uint32_t a, b;
    const sbx_nav *n = nav_world();
    char why[100];
    T_CASE("behind one on its ILS, far out");
    T_EQ_INT(nav_world_apt(&apt), 0);
    s = play_start_on(&apt, 3);
    sbx_sim_set_nav(s, n, "XXDB 2601");
    sbx_nav_drop(n);
    a = on_downwind(s, "v s p 28l 4 C172");
    b = play_add(s, "i l j NOLDA 3000 A320");
    snprintf(why, sizeof why, "%s", play_text(TE(sweatbox_refused_after_not_landing), name_of(s, b)));
    NO(a, after(s, b), why);
    OK(b, "app i28l nolda");
    T_EQ_INT(play_at(s, b)->app_cleared, 1);
    OK(a, after(s, b));
    T_ASSERT(sim_get(s, a)->after_ft > 8.0 * NM_FT);
    play_run(s, 30);
    T_ASSERT(sim_get(s, a)->after == b && !sim_get(s, a)->after_turns);
    T_ASSERT(turns_base(s, a, 900) > 1.0);
    T_ASSERT(nearest(s, a, b) > 1.5);
    T_ASSERT(play_at(s, b)->on_ground);
    b = play_add(s, "i l j NOLDA 3000 A320"); /* and the missed approach of one */
    OK(b, "app i28l nolda");
    a = on_downwind(s, "v s p 28l 4 C172");
    OK(a, after(s, b));
    play_heard[0] = '\0';
    OK(b, "missed");
    play_run(s, 1);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_after_away), name_of(s, b))));
    T_ASSERT(sim_get(s, a)->after == 0);
    sbx_sim_free(s);
    sbx_apt_free(&apt);
}

static void test_whom(void)
{
    sbx_sim *s = play_start(5);
    uint32_t a, b, c;
    char line[60];
    T_CASE("whom: nobody, one, several");
    a = on_downwind(s, "v s p 28l 4 C172");
    NO(a, "follow", play_text(TE(sweatbox_refused_first_who), "follow"));
    NO(a, "follow final", play_text(TE(sweatbox_refused_first_who), "follow"));
    NO(a, "follow zz99", play_text(TE(sweatbox_refused_first_unknown), "zz99"));
    NO(a, "follow b738", play_text(TE(sweatbox_refused_first_unknown), "b738"));
    b = play_add(s, "i l j 28l 8 A320");
    OK(a, "follow");
    T_EQ_STR(play_said, play_text(TE(sweatbox_answer_after), name_of(s, b)));
    OK(a, "ext"); /* that ends it */
    T_ASSERT(sim_get(s, a)->after == 0 && sim_get(s, a)->extend);
    OK(a, "follow a320");
    T_ASSERT(sim_get(s, a)->after == b && !sim_get(s, a)->extend); /* and that ends the other */
    OK(a, "follow 320 final");
    OK(a, "follow airbus");
    OK(a, "follow final");
    NO(a, "follow boeing", play_text(TE(sweatbox_refused_first_unknown), "boeing"));
    NO(a, "follow airbus base", play_text(TE(sweatbox_refused_first_who), "follow"));
    c = play_add(s, "i m j 28l 11 A320");
    snprintf(line, sizeof line, "follow %s", name_of(s, b) + strlen(name_of(s, b)) - 3u); /* the end of its callsign */
    OK(a, line);
    T_EQ_INT((long long)sim_get(s, a)->after, (long long)b);
    NO(a, "follow", play_text(TE(sweatbox_refused_first_who), "follow"));
    snprintf(line, sizeof line, "%s", play_text(TE(sweatbox_refused_first_several), "a320", name_of(s, b), name_of(s, c)));
    NO(a, "follow a320", line);
    NO(a, "follow a320 taxi b", TE(sweatbox_refused_not_on_ground));
    NO(a, "follow me to the beach", play_text(TE(sweatbox_refused_first_who), "follow"));
    snprintf(line, sizeof line, "giveway %s", name_of(s, b));
    NO(a, line, TE(sweatbox_refused_not_on_ground));
    T_EQ_INT((long long)sim_get(s, a)->after, (long long)b); /* nothing of that changed anything */
    sbx_sim_free(s);
}

/* The airliners by the names that people have for them. */
static void test_families(void)
{
    static const struct {
        const char *type, *is, *not;
    } F[] = {{"B738", "737 b737 boeing b738", "777 320"}, {"B38M", "737 boeing", "738 787"}, {"B77W", "777 b777", "737 767"}, {"B789", "787", "777"}, {"B752", "757", "737"},
             {"A320", "320 a320 airbus", "321 330"}, {"A20N", "320 a320", "321"}, {"A21N", "321", "320"}, {"A333", "330 a330", "320 340"}, {"A359", "350", "330"}, {"A319", "319", "320"}};
    size_t i;
    int no;
    for (i = 0; i < sizeof F / sizeof F[0]; i++) {
        sbx_sim *s = play_start(5);
        uint32_t a, b;
        char line[60], w[12];
        T_CASE(F[i].type);
        a = on_downwind(s, "v s p 28l 4 C172");
        snprintf(line, sizeof line, "i l j 28l 8 %s", F[i].type);
        b = play_add(s, line);
        for (no = 0; no < 2; no++) {
            const char *p = no ? F[i].not : F[i].is;
            while (*p != '\0') {
                size_t n = strcspn(p, " ");
                snprintf(w, sizeof w, "%.*s", (int)n, p);
                p += n + (p[n] == ' ');
                snprintf(line, sizeof line, "follow %s", w);
                if (strstr(name_of(s, b), w) != NULL)
                    continue; /* its callsign has those figures */
                if (no)
                    NO(a, line, play_text(TE(sweatbox_refused_first_unknown), w));
                else
                    OK(a, line);
            }
        }
        T_EQ_INT((long long)sim_get(s, a)->after, (long long)b);
        sbx_sim_free(s);
    }
}

static void test_not(void)
{
    sbx_sim *s = play_start(5);
    uint32_t a, b, c;
    char why[200];
    T_CASE("whom not");
    a = on_downwind(s, "v s p 28l 4 C172");
    NO(a, after(s, a), TE(sweatbox_refused_after_itself));
    b = play_add(s, "i l j @GA1 A320");
    snprintf(why, sizeof why, "%s", play_text(TE(sweatbox_refused_after_on_ground), name_of(s, b)));
    NO(a, after(s, b), why);
    b = play_add(s, "i l j -100 9 5000 A320"); /* just flies */
    snprintf(why, sizeof why, "%s", play_text(TE(sweatbox_refused_after_not_landing), name_of(s, b)));
    NO(a, after(s, b), why);
    NO(b, after(s, a), TE(sweatbox_refused_not_in_pattern));
    b = play_add(s, "i l j 28r 6 A320");
    snprintf(why, sizeof why, "%s", play_text(TE(sweatbox_refused_after_other_runway), name_of(s, b), "28R"));
    NO(a, after(s, b), why);
    b = play_add(s, "v s p 10r 6 C172"); /* the other end of its own */
    snprintf(why, sizeof why, "%s", play_text(TE(sweatbox_refused_after_other_runway), name_of(s, b), "10R"));
    NO(a, after(s, b), why);
    b = play_add(s, "i l j 28l 22 A320");
    snprintf(why, sizeof why, "%s", play_text(TE(sweatbox_refused_after_far), name_of(s, b), 22));
    NO(a, after(s, b), why);
    b = joins(s, "v s p 28l 4 C172", "erd 28l"); /* it comes into the circuit only now */
    snprintf(why, sizeof why, "%s", play_text(TE(sweatbox_refused_after_behind), name_of(s, b)));
    NO(a, after(s, b), why);
    OK(b, after(s, a)); /* the other way round */
    snprintf(why, sizeof why, "%s", play_text(TE(sweatbox_refused_after_each_other), name_of(s, b)));
    c = play_add(s, "v s p 28l 1 C172");
    NO(a, after(s, b), why);
    OK(b, "erd 28l"); /* that ends it */
    T_ASSERT(sim_get(s, b)->after == 0);
    OK(a, after(s, c));
    snprintf(why, sizeof why, "%s", play_text(TE(sweatbox_refused_after_taken), name_of(s, a), name_of(s, c), name_of(s, a)));
    NO(b, after(s, c), why);
    UNTIL(c, SBX_ST_LANDING, 120);
    snprintf(why, sizeof why, "%s", play_text(TE(sweatbox_refused_after_on_ground), name_of(s, c)));
    NO(a, after(s, c), why);
    sbx_sim_delete_all(s);

    T_CASE("on base and final: only what still makes sense");
    a = play_add(s, "v s p 28l 6 C172");
    b = play_add(s, "v s p 28l 3 C172");
    OK(a, after(s, b)); /* three miles between them */
    T_EQ_STR(play_at(s, a)->status, play_text("%s, %s, %s", play_text(TE(sweatbox_status_final), "28L"), play_text(TE(sweatbox_remark_lands_behind), name_of(s, b)),
                                              TE(sweatbox_remark_not_cleared_land)));
    NO(b, after(s, a), play_text(TE(sweatbox_refused_after_each_other), name_of(s, a)));
    OK(a, "ga");
    T_ASSERT(sim_get(s, a)->after == 0);
    a = play_add(s, "v s p 28l 6 C172");
    NO(b, after(s, a), play_text(TE(sweatbox_refused_after_behind), name_of(s, a)));
    c = play_add(s, "i l j 28l 6.5 A320"); /* much faster than the one ahead */
    snprintf(why, sizeof why, "%s", play_text(TE(sweatbox_refused_after_close), name_of(s, b)));
    NO(c, after(s, b), why);
    sbx_sim_delete_all(s);
    a = play_add(s, "v m t 28l 5 B350"); /* and one ahead that will be slower than it looks, because it follows another one */
    b = play_add(s, "v s p 28l 8 PA34");
    c = play_add(s, "i l j 28l 11.5 GLF4");
    T_EQ_INT(follow_can(s, sim_get(s, c), sim_get(s, b), why, sizeof why), 0);
    OK(b, after(s, a));
    snprintf(why, sizeof why, "%s", play_text(TE(sweatbox_refused_after_close), name_of(s, b)));
    NO(c, after(s, b), why);
    c = on_downwind(s, "v s p 28l 4 C172");
    a = play_add(s, "v s p 28l 6 C172");
    snprintf(why, sizeof why, "%s", play_text(TE(sweatbox_refused_after_not_turned), name_of(s, c)));
    NO(a, after(s, c), why);
    sbx_sim_delete_all(s);
    a = on_downwind(s, "v s p 28l 4 C172"); /* on base: they come nearer to each other than their ways are different */
    UNTIL(a, SBX_ST_BASE, 300);
    play_run(s, 3);
    b = play_add(s, "v s p 28l 1 DA40");
    snprintf(why, sizeof why, "%s", play_text(TE(sweatbox_refused_after_close), name_of(s, b)));
    NO(a, after(s, b), why);
    sbx_sim_delete_all(s);
    a = on_downwind(s, "v s p 28l 4 C172");
    play_run(s, 20);
    c = play_add(s, "v s p 28l 1 DA40");
    UNTIL(a, SBX_ST_BASE, 300);
    OK(a, after(s, c)); /* that one is nearly down */
    T_ASSERT(nearest(s, a, c) > 0.7);
    sbx_sim_free(s);
}

/* What ends it, and how it goes on then. */
static void test_ends(void)
{
    static const struct {
        const char *who, *line; /* "me" or "it" */
        int reports, base;      /* 1: it turns base at once */
    } T[] = {{"it", "ga", 1, 1}, {"it", "del", 2, 1}, {"it", "tl 100", 1, 1}, {"it", "app 28r", 1, 1}, {"it", "eld 28l", 1, 1}, {"it", "ef 16", 1, 1},
             {"me", "tb", 0, 1}, {"me", "ext", 0, 0}, {"me", "msa", 0, 1}, {"me", "tl 100", 0, 0}, {"me", "eld 28l", 0, 0}, {"me", "app 28l", 0, 0},
             {"me", "visual 28l", 0, 0}, {"me", "fph", 0, 0}, {"me", "dct 16", 0, 0}};
    static const char *const KEEP[] = {"ps 1.5", "spd 80", "cl", "tg", "fs", "ml3", "mr3", "cm 1500", "contact tower", "id"};
    size_t i;
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        sbx_sim *s = play_start(5);
        uint32_t a, b;
        T_CASE(T[i].line);
        a = on_downwind(s, "v s p 28l 4 C172");
        b = play_add(s, "i l j 28l 6 A320");
        OK(a, after(s, b));
        play_run(s, 75); /* well past its base turn, and the other one is on short final */
        T_ASSERT(sim_get(s, a)->after == b);
        T_EQ_INT(play_at(s, a)->st, SBX_ST_DOWNWIND);
        play_heard[0] = '\0';
        if (strcmp(T[i].who, "me") == 0) {
            OK(a, T[i].line);
            T_ASSERT(sim_get(s, a)->after == 0 || (sim_get(s, a)->nav != NAV_LEG && sim_get(s, a)->nav != NAV_PATH));
            T_EQ_STR(play_at(s, a)->behind, "");
            T_ASSERT(strstr(play_at(s, a)->status, "follows") == NULL);
        } else {
            char away[200];
            snprintf(away, sizeof away, "%s", T[i].reports == 2 ? TE(sweatbox_report_after_gone) : play_text(TE(sweatbox_report_after_away), name_of(s, b)));
            OK(b, T[i].line);
            play_run(s, 1);
            T_ASSERT(play_was_heard(away));
        }
        play_run(s, 2);
        T_ASSERT(sim_get(s, a)->after == 0);
        T_EQ_INT(play_at(s, a)->st == SBX_ST_BASE, T[i].base);
        if (T[i].base) {
            play_heard[0] = '\0';
            UNTIL(a, SBX_ST_LANDING, 600);
            T_ASSERT(!play_was_heard(TE(sweatbox_report_after_gone)));
        }
        sbx_sim_free(s);
    }
    for (i = 0; i < sizeof KEEP / sizeof KEEP[0]; i++) {
        sbx_sim *s = play_start(5);
        uint32_t a, b;
        T_CASE(KEEP[i]);
        a = on_downwind(s, "v s p 28l 4 C172");
        b = play_add(s, "i l j 28l 6 A320");
        OK(a, after(s, b));
        play_run(s, 20);
        OK(a, KEEP[i]);
        play_run(s, 5);
        T_EQ_INT((long long)sim_get(s, a)->after, (long long)b);
        T_ASSERT(nearest(s, a, b) > 1.0);
        sbx_sim_free(s);
    }
    { /* and what it ends itself */
        sbx_sim *s = play_start(5);
        uint32_t a, b;
        T_CASE("a short approach was told before");
        a = joins(s, "v s p 28l 4 C172", "erd 28l");
        b = play_add(s, "i l j 28l 14 A320");
        UNTIL(a, SBX_ST_DOWNWIND, 600);
        OK(a, "msa");
        T_ASSERT(sim_get(s, a)->short_app);
        OK(a, after(s, b));
        T_ASSERT(!sim_get(s, a)->short_app);
        T_ASSERT(turns_base(s, a, 600) > 0.2);
        T_ASSERT(nearest(s, a, b) > 1.0);
        sbx_sim_free(s);
    }
    { /* the other way round into the base: the 270 is flown when it is its turn */
        sbx_sim *s = play_start(5);
        uint32_t a, b;
        int i270 = 0, k;
        T_CASE("m2");
        a = on_downwind(s, "v s p 28l 4 C172");
        b = play_add(s, "i l j 28l 6 A320");
        OK(a, after(s, b));
        OK(a, "m2");
        for (k = 0; k < 6000 && !play_at(s, a)->on_ground; k++) {
            play_step(s);
            i270 |= sim_get(s, a)->turn_270;
        }
        T_ASSERT(i270 && play_at(s, a)->on_ground && play_at(s, b)->on_ground);
        sbx_sim_free(s);
    }
}

static void test_chain(void)
{
    sbx_sim *s = play_start(9);
    uint32_t a, b, c, d;
    double ab = 99.0, bc = 99.0, cd = 99.0;
    int i;
    T_CASE("three behind an airliner, one after the other");
    a = play_add(s, "i l j 28l 9 A320");
    b = joins(s, "v s p 28l 3 C172", "erd 28l");
    c = joins(s, "v s p 28l 4.5 C172", "erd 28l");
    d = joins(s, "v s p 28l 6 P28A", "erd 28l");
    OK(b, after(s, a));
    OK(c, after(s, b));
    OK(d, "follow"); /* the other two are taken */
    T_EQ_INT((long long)sim_get(s, d)->after, (long long)c);
    NO(b, after(s, d), play_text(TE(sweatbox_refused_after_each_other), name_of(s, d)));
    for (i = 0; i < 9000 && !play_at(s, d)->on_ground; i++) {
        const ac *x[4];
        size_t k;
        play_step(s);
        x[0] = sim_get(s, a);
        x[1] = sim_get(s, b);
        x[2] = sim_get(s, c);
        x[3] = sim_get(s, d);
        for (k = 0; k < 3u; k++) {
            double *least = k == 0 ? &ab : k == 1 ? &bc : &cd;
            if (!x[k]->pub.on_ground && in_pattern(x[k]) && in_pattern(x[k + 1u]) && x[k]->leg >= SBX_ST_BASE && x[k + 1u]->leg >= SBX_ST_BASE)
                *least = fmin(*least, sbx_xy_dist(x[k]->p, x[k + 1u]->p) / NM_FT);
            T_ASSERT(!x[k + 1u]->pub.on_ground || x[k]->pub.on_ground); /* in that order */
        }
    }
    T_ASSERT(play_at(s, d)->on_ground);
    if (ab < 1.0 || bc < 1.0 || cd < 1.0) /* straight: one is over the threshold when the next one turns its usual base, a mile out */
        t_fail(__FILE__, __LINE__, "%.2f, %.2f and %.2f miles between them", ab, bc, cd);
    sbx_sim_free(s);

    T_CASE("a faster one in the circuit becomes slower behind a slow one");
    s = play_start(9);
    a = joins(s, "v s p 28l 3 C172", "erd 28l");
    b = joins(s, "v s p 28l 5 SR22", "erd 28l");
    OK(b, after(s, a));
    UNTIL(b, SBX_ST_DOWNWIND, 400);
    play_run(s, 15);
    T_ASSERT(play_at(s, b)->ias_kt < sim_get(s, b)->t->downwind_kt - 5.0);
    T_ASSERT(play_at(s, b)->ias_kt > sim_get(s, b)->t->min_kt);
    T_ASSERT(nearest(s, b, a) > 0.9);
    sbx_sim_free(s);
}

static void test_other_runways(void)
{
    sbx_sim *s = play_start(5);
    uint32_t a, b;
    T_CASE("one to a runway that crosses");
    a = on_downwind(s, "v s p 28l 4 C172");
    b = play_add(s, "v s p 34 4 C172");
    OK(a, after(s, b));
    play_heard[0] = '\0';
    (void)nearest(s, a, b);
    T_ASSERT(play_at(s, b)->on_ground);
    T_ASSERT(!play_was_heard(play_text(TE(sweatbox_report_after_away), name_of(s, b))));
    sbx_sim_free(s);
}

static void test_helicopter(void)
{
    sbx_sim *s = play_start(5);
    uint32_t a, b;
    T_CASE("a helicopter flies the circuit as others do, and a landing beside the runway is none");
    a = joins(s, "v s h 28l 3 R44", "erd 28l");
    b = play_add(s, "i l j 28l 8 A320");
    OK(a, after(s, b));
    UNTIL(a, SBX_ST_DOWNWIND, 400);
    T_ASSERT(sim_get(s, a)->after == b || play_at(s, b)->on_ground);
    T_ASSERT(nearest(s, a, b) > 1.0);
    T_ASSERT(play_at(s, b)->on_ground);
    a = play_add(s, "v s h -200 3 1000 R44");
    b = on_downwind(s, "v s p 28l 4 C172");
    OK(a, "land @GA1");
    NO(b, after(s, a), play_text(TE(sweatbox_refused_after_not_landing), name_of(s, a)));
    NO(a, after(s, b), TE(sweatbox_refused_not_in_pattern));
    sbx_sim_free(s);
}

static void test_never_for_ever(void)
{
    sbx_sim *s = play_start(5);
    uint32_t a, b, since;
    int i;
    double far_nm = 0.0;
    T_CASE("the one ahead circles and circles");
    a = on_downwind(s, "v s p 28l 4 C172");
    b = play_add(s, "i l j 28l 7 A320");
    OK(b, "orbit l");
    OK(a, after(s, b));
    play_heard[0] = '\0';
    for (i = 0; i < 6000 && play_at(s, a)->waits == SBX_WAITS_NO; i++)
        play_step(s);
    since = s->st.ms / 1000u;
    T_EQ_INT(play_at(s, a)->waits, SBX_WAITS_YOU);
    T_ASSERT(since - play_at(s, a)->waits_s <= 1u);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_after_far), name_of(s, b))));
    T_EQ_STR(play_at(s, a)->behind, name_of(s, b));
    play_heard[0] = '\0';
    for (i = 0; i < 6000 && play_at(s, a)->st == SBX_ST_DOWNWIND; i++) {
        play_step(s);
        far_nm = fmax(far_nm, sbx_dist_nm(play_at(s, a)->pos, sbx_from_xy(&s->f->g.pl, s->f->g.p[s->f->g.first[0]])));
    }
    T_EQ_INT(play_at(s, a)->st, SBX_ST_BASE);
    T_EQ_INT(play_at(s, a)->waits, SBX_WAITS_NO);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_report_after_long), name_of(s, b))));
    T_ASSERT(!play_was_heard(play_text(TE(sweatbox_report_after_far), name_of(s, b)))); /* once is enough */
    T_ASSERT(far_nm > 8.0 && far_nm < 18.0);
    UNTIL(a, SBX_ST_LANDING, 1200);

    T_CASE("tb ends the wait");
    a = on_downwind(s, "v s p 28l 4 C172");
    OK(a, after(s, b));
    for (i = 0; i < 6000 && play_at(s, a)->waits == SBX_WAITS_NO; i++)
        play_step(s);
    OK(a, "tb");
    play_step(s);
    T_EQ_INT(play_at(s, a)->waits, SBX_WAITS_NO);
    T_EQ_INT(play_at(s, a)->st, SBX_ST_BASE);
    sbx_sim_free(s);
}

static void test_saved(void)
{
    sbx_sim *s = play_start(5), *t;
    sbx_sim_config cfg;
    uint32_t a, b;
    buf x;
    char err[200] = "";
    int i;
    size_t k;
    T_CASE("saved while it follows: it goes on as the one it was made from");
    a = on_downwind(s, "v s p 28l 4 C172");
    b = play_add(s, "i l j 28l 7 A320");
    OK(a, after(s, b));
    play_run(s, 40);
    memset(&cfg, 0, sizeof cfg);
    t = sbx_sim_new(&cfg);
    (void)sbx_sim_command(t, 0, "add v s p @GA1 C172", NULL, NULL); /* its numbers are others */
    buf_init(&x, 1u << 24);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    sbx_sim_set_paused(t, 0);
    T_ASSERT(t->st.n == 2u && t->st.a[0].after == t->st.a[1].pub.id);
    T_EQ_STR(t->st.a[0].pub.status, play_at(s, a)->status);
    T_EQ_STR(t->st.a[0].pub.behind, play_at(s, a)->behind);
    for (i = 0; i < 2500; i++) {
        play_step(s);
        sbx_sim_step(t);
        for (k = 0; k < 2u; k++)
            if (sbx_xy_dist(s->st.a[k].p, t->st.a[k].p) > 0.01 || strcmp(s->st.a[k].pub.status, t->st.a[k].pub.status) != 0) {
                t_fail(__FILE__, __LINE__, "after %d steps: \"%s\" and \"%s\"", i, s->st.a[k].pub.status, t->st.a[k].pub.status);
                i = 2500;
                break;
            }
    }
    T_ASSERT(play_at(s, a)->on_ground);
    buf_free(&x);
    sbx_sim_free(t);

    T_CASE("back to when it followed");
    OK(0, "back 480");
    T_EQ_INT((long long)sim_get(s, a)->after, (long long)b);
    T_EQ_STR(play_at(s, a)->behind, name_of(s, b));
    sbx_sim_set_paused(s, 0);
    T_ASSERT(nearest(s, a, b) > 1.5);
    T_ASSERT(play_at(s, b)->on_ground);
    sbx_sim_free(s);
}

/* Circuits with several aircraft of all sizes. Each is told to follow whoever it can. With trouble, some are told other things. */
static void test_many(int trouble)
{
    enum { ROUNDS = 40, MOST = 6 };
    static const char *const RW[] = {"28l", "10r", "16", "34"}, *const TYPE[] = {"s p", "s p", "s p", "l j", "m t", "s h", "h j"};
    static const char *const X[] = {"ga", "del", "ml3", "tl 200", "ext", "m2", "tb", "msa", "spd 80", "ps 2", "elb 28l", "follow", "tg"};
    int round, told = 0, pairs = 0, close = 0;
    T_CASE(trouble ? "many, and some do something else" : "many");
    dice = trouble ? 99991u : 7919u;
    for (round = 0; round < ROUNDS; round++) {
        sbx_sim *s = play_start((uint64_t)round + 100u);
        const char *rw = RW[round % 4], *side = round % 8 < 4 ? "erd" : "eld";
        double least[MOST + 2];
        int own[MOST + 2], k, step, n = 3 + (int)rnd(4); /* own: it was told something else, and so comes near to others by order */
        size_t i;
        for (k = 0; k < MOST + 2; k++) {
            least[k] = 99.0;
            own[k] = 0;
        }
        for (k = 0; k < n; k++) {
            char line[60];
            unsigned type = rnd(7), out = rnd(10), told_in = rnd(3);
            uint32_t id;
            snprintf(line, sizeof line, "v %s %s %.1f", TYPE[type], rw, 3.0 + 2.2 * k + 0.1 * out);
            id = play_add(s, line);
            snprintf(line, sizeof line, "%s %s", side, rw);
            if (told_in != 0 || k == 0)
                OK(id, line);
        }
        for (step = 0; step < 15000 && s->st.n > 0; step++) {
            play_step(s);
            for (i = 0; i < s->st.n; i++) {
                ac *c = &s->st.a[i];
                const ac *o = c->after != 0 ? sim_get(s, c->after) : NULL;
                if (o != NULL && !own[c->pub.id % (MOST + 2)] && !own[o->pub.id % (MOST + 2)] && c->nav == NAV_LEG && o->nav == NAV_LEG && c->leg >= SBX_ST_BASE && o->leg >= SBX_ST_BASE && !o->pub.on_ground)
                    least[c->pub.id % (MOST + 2)] = fmin(least[c->pub.id % (MOST + 2)], sbx_xy_dist(c->p, o->p) / NM_FT);
                /* one that ends its circle and turns then needs nobody */
                if (o != NULL && !c->after_turns && c->pub.waits != SBX_WAITS_YOU && c->nav == NAV_LEG && c->leg == SBX_ST_DOWNWIND) {
                    rwview rv;
                    T_ASSERT(ground_rolling_view(s, c, &rv) == 0);
                    if (c->u_base - rw_u(&rv, c->p) > 7.5 * NM_FT)
                        t_fail(__FILE__, __LINE__, "round %d, step %d: %s is far out, and nobody is told", round, step, c->pub.callsign);
                }
                if (step % 50 == 0 && !c->pub.on_ground && c->after == 0 && !c->extend) {
                    size_t j;
                    for (j = 0; j < s->st.n && c->after == 0; j++) {
                        char line[40], why[200];
                        if (j == i || follow_can(s, c, &s->st.a[j], why, sizeof why) != 0)
                            continue;
                        snprintf(line, sizeof line, "follow %s", s->st.a[j].pub.callsign);
                        T_EQ_INT(sbx_sim_command(s, c->pub.id, line, NULL, NULL), 0);
                        c = &s->st.a[i];
                        told++;
                    }
                }
                if (c->pub.st == SBX_ST_CLEAR || (c->pub.on_ground && c->pub.gs_kt < 1.0))
                    (void)sbx_sim_command(s, c->pub.id, "del", NULL, NULL);
            }
            if (trouble && step < 4000 && step % 50 == 0 && rnd(10) == 0 && s->st.n > 1u) {
                const char *x = X[rnd((unsigned)(sizeof X / sizeof X[0]))];
                uint32_t id = s->st.a[rnd((unsigned)s->st.n)].pub.id;
                own[id % (MOST + 2)] |= sbx_sim_command(s, id, x, NULL, NULL) == 0 && strcmp(x, "follow") != 0;
            }
        }
        for (k = 0; k < MOST + 2; k++) {
            pairs += least[k] < 90.0;
            close += least[k] < 0.6; /* half of what two small ones need is 0.75: one with less is not told to. The rest is for what cannot be foreseen exactly */
        }
        for (i = 0; !trouble && i < s->st.n; i++)
            t_fail(__FILE__, __LINE__, "round %d: %s still flies: %s", round, s->st.a[i].pub.callsign, s->st.a[i].pub.status);
        sbx_sim_free(s);
    }
    T_ASSERT(told > 60 && pairs > (trouble ? 5 : 50));
    if (close > 0)
        t_fail(__FILE__, __LINE__, "%d of %d came closer than 0.6 miles", close, pairs);
}

void suite_sbx_number(void)
{
    test_behind_final();
    test_without();
    test_instruments();
    test_whom();
    test_families();
    test_not();
    test_ends();
    test_chain();
    test_other_runways();
    test_helicopter();
    test_never_for_ever();
    test_saved();
    test_many(0);
    test_many(1);
}
