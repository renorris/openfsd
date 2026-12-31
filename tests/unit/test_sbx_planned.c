/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The approach at the destination, chosen before the departure: it stays in the plan whatever changes in that, until another one is said,
 * and the aircraft flies it. From XXDB to XXDC of nav_world.h, which has the same procedures: its ILS to 10L is what an aircraft finds by
 * itself. */
#include <string.h>

#include "nav_world.h"
#include "sbx_play.h"
#include "sbx_worlds.h"
#include "suites.h"
#include "sweatbox/internal.h"

#define FILED "fp a320 140 xxdb lumi1a lumix cav xxdc"

static const char *plan_of(const sbx_sim *s, uint32_t id) /* "XXDC LUMI1A LUMI2R I10R/GERPA" */
{
    static char z[4][80];
    static unsigned at;
    static sbx_fms f;
    char *out = z[at++ & 3u];
    out[0] = '\0';
    if (sbx_sim_fms(s, id, &f) == 1)
        text_snprintf(out, sizeof z[0], "%s %s %s %s/%s", f.arr, f.sid[0] ? f.sid : "-", f.star[0] ? f.star : "-", f.app[0] ? f.app : "-", f.app_trans);
    return out;
}

static int passes(const sbx_sim *s, uint32_t id, const char *fix) /* how often its plan has it */
{
    static sbx_fms f;
    size_t i;
    int n = 0;
    if (sbx_sim_fms(s, id, &f) == 1)
        for (i = 0; i < f.nleg; i++)
            n += strcmp(f.leg[i].name, fix) == 0;
    return n;
}

static void test_stays(void)
{
    static const struct {
        const char *before, *then, *plan;
    } IS[] = {
        {"expect i10r", "sid lumi1a", "XXDC LUMI1A - I10R/DORUN"},
        {"expect i10r", "clr to xxdc sid lumi1a cvia sq 4321", "XXDC LUMI1A - I10R/DORUN"},
        {"expect i10r", "clr sq 4321 rte lumi1a lumix tevka", "XXDC LUMI1A LUMI2R I10R/DORUN"},
        {"expect i10r", "fp a320 160 xxdb lumi1a lumix tevka xxdc", "XXDC LUMI1A LUMI2R I10R/DORUN"},
        {"expect i10r", "asfiled", "XXDC LUMI1A - I10R/DORUN"},
        {"expect i10r", "rwy 28r", "XXDC LUMI1A - I10R/DORUN"},
        {"expect i10r", "star lumi2r", "XXDC LUMI1A LUMI2R I10R/DORUN"},
        {"expect i10r", "star lumi2r 10r", "XXDC LUMI1A LUMI2R I10R/DORUN"},
        {"expect r28lz", "star lumi2r 28l", "XXDC LUMI1A LUMI2R R28LZ/GERPA"}, /* not the ILS to that runway */
        {"expect i28l nolda", "fp a320 160 xxdb lumi1a lumix tevka xxdc", "XXDC LUMI1A LUMI2R I28L/NOLDA"}, /* and where it begins */
        {"star lumi2r", "expect i10r", "XXDC LUMI1A LUMI2R I10R/DORUN"},
        /* the last word counts: another runway, another airport */
        {"expect i10r", "star lumi2r 10l", "XXDC LUMI1A LUMI2R I10L/DORUN"},
        {"expect i10r", "fp a320 140 xxdb lumi1a lumix lumi2r/10l xxdc", "XXDC LUMI1A LUMI2R I10L/DORUN"},
        {"expect i10r", "fp a320 140 xxdb lumi1a lumix cav xxfa", "XXFA LUMI1A - -/"},
        /* only news: its way stays as it is */
        {"expect i10r", "expect i28l vectors", "XXDC LUMI1A - I10R/DORUN"},
        {"expect i10r", "expect visual 28l", "XXDC LUMI1A - I10R/DORUN"},
    };
    size_t i;
    sbx_sim *s;
    uint32_t id;
    T_CASE("the approach that was chosen on the ground stays in the plan");
    for (i = 0; i < sizeof IS / sizeof IS[0]; i++) {
        s = worlds_one(60, 0);
        id = play_add(s, "i l j @S1 a320");
        OK(id, FILED);
        T_EQ_STR(plan_of(s, id), "XXDC LUMI1A - I10L/DORUN");
        OK(id, IS[i].before);
        OK(id, IS[i].then);
        T_EQ_STR(plan_of(s, id), IS[i].plan);
        sbx_sim_free(s);
    }

    T_CASE("also when a controller files the plan again, and after a word that was refused");
    s = worlds_one(61, 0);
    id = play_add(s, "i l j @S1 a320");
    OK(id, FILED);
    OK(id, "expect i10r");
    T_EQ_INT(sbx_sim_amend(s, id, NULL, "XXDB", "XXDC", 18000, 'I', "LUMI1A LUMIX TEVKA", NULL), 0);
    T_EQ_STR(plan_of(s, id), "XXDC LUMI1A LUMI2R I10R/DORUN");
    T_ASSERT(play_cmd(s, id, "clr sq 4321 cm 200ft rte lumi1a lumix cav") != 0);
    T_ASSERT(play_cmd(s, id, "expect i11r") != 0);
    T_ASSERT(play_cmd(s, id, "star banor9x") != 0);
    T_EQ_STR(plan_of(s, id), "XXDC LUMI1A LUMI2R I10R/DORUN");
    OK(id, FILED);
    T_EQ_STR(plan_of(s, id), "XXDC LUMI1A - I10R/DORUN");

    T_CASE("a choice that is over does not come back");
    OK(id, "star lumi2r 10l");
    OK(id, FILED);
    T_EQ_STR(plan_of(s, id), "XXDC LUMI1A - I10L/DORUN");
    OK(id, "expect i10r");
    OK(id, "fp a320 140 xxdb lumi1a lumix cav xxfa");
    OK(id, FILED);
    T_EQ_STR(plan_of(s, id), "XXDC LUMI1A - I10L/DORUN");
    sbx_sim_free(s);
}

/* Back to where it is, and to an airport where somebody works: there no approach comes by itself. */
static void test_worked(void)
{
    sbx_sim *s = worlds_one(62, 1);
    uint32_t id = play_add(s, "i l j @S1 a320");
    T_CASE("the same to an airport of the session");
    T_EQ_INT(sbx_sim_work(s, NAV_TWIN, 1), 0);
    OK(id, FILED);
    T_EQ_STR(plan_of(s, id), "XXDC LUMI1A - -/");
    OK(id, "expect i10r");
    T_EQ_STR(plan_of(s, id), "XXDC LUMI1A - I10R/DORUN");
    OK(id, "clr sq 4321 rte lumi1a lumix tevka");
    T_EQ_STR(plan_of(s, id), "XXDC LUMI1A - I10R/FERGU"); /* it begins where that fits */
    T_EQ_INT(passes(s, id, "TEVKA"), 1);
    OK(id, "star lumi2r.tevka");
    T_EQ_STR(plan_of(s, id), "XXDC LUMI1A LUMI2R I10R/DORUN");
    T_ASSERT(passes(s, id, "DORUN") == 1 && passes(s, id, "FERGU") == 0);
    OK(id, FILED);
    T_EQ_STR(plan_of(s, id), "XXDC LUMI1A - I10R/DORUN");
    id = play_add(s, "i l j @S2 a320");
    OK(id, "fp a320 140 xxdb lumi1a lumix cav xxdb");
    OK(id, "expect i28l gerpa");
    OK(id, "clr sq 4322 rte lumi1a lumix tevka");
    T_EQ_STR(plan_of(s, id), "XXDB LUMI1A - I28L/GERPA");
    sbx_sim_free(s);
}

static void test_saved(void)
{
    sbx_sim *s = worlds_one(63, 0), *t = worlds_one(64, 0);
    uint32_t id = play_add(s, "i l j @S1 a320");
    char err[200] = "";
    buf b;
    T_CASE("a saved session knows what was chosen");
    OK(id, FILED);
    OK(id, "expect i28l nolda");
    buf_init(&b, 1u << 22);
    T_EQ_INT(sbx_sim_save(s, &b), 0);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&b), err, sizeof err), 0);
    buf_free(&b);
    sbx_sim_free(s);
    s = t;
    OK(id, "fp a320 140 xxdb lumi1a lumix tevka xxdc");
    T_EQ_STR(plan_of(s, id), "XXDC LUMI1A LUMI2R I28L/NOLDA");
    sbx_sim_free(s);
}

static void test_flown(void)
{
    sbx_sim *s = worlds_one(65, 1);
    uint32_t id = play_add(s, "i l j @S1 a320");
    T_CASE("and it flies that one: where somebody works, it waits for its clearance");
    T_EQ_INT(sbx_sim_work(s, NAV_TWIN, 1), 0);
    OK(id, FILED);
    OK(id, "expect i10r");
    OK(id, "clr to xxdc sid lumi1a cvia sq 4321");
    OK(id, "taxi 28L cross 16");
    OK(id, "cto");
    UNTIL(id, SBX_ST_DEPARTING, 1000);
    T_EQ_STR(plan_of(s, id), "XXDC LUMI1A - I10R/DORUN");
    OK(id, "app"); /* the one that it expects */
    T_EQ_STR(plan_of(s, id), "XXDC LUMI1A - I10R/DORUN");
    UNTIL(id, SBX_ST_LANDING, 4000);
    T_EQ_STR(play_at(s, id)->runway, "10R");
    T_EQ_STR(play_at(s, id)->at, "XXDC");
    UNTIL(id, SBX_ST_CLEAR, 400);
    T_EQ_STR(sim_get(s, id)->chose, ""); /* the next flight is another one */
    sbx_sim_free(s);

    T_CASE("where nobody works, it lands by itself");
    s = worlds_one(66, 0);
    id = play_add(s, "i l j @S1 a320");
    OK(id, FILED);
    OK(id, "expect i10r");
    OK(id, "taxi 28L cross 16");
    OK(id, "cto");
    UNTIL(id, SBX_ST_DEPARTING, 1000);
    {
        sbx_apt twin;
        sbx_runway r[2];
        double nearest[2] = {1e9, 1e9}, left = 4500.0;
        int k;
        T_EQ_INT(nav_world_twin_apt(&twin), 0);
        T_EQ_INT(sbx_apt_runway(&twin, "10R", &r[0]), 0);
        T_EQ_INT(sbx_apt_runway(&twin, "10L", &r[1]), 0);
        for (; left > 0.0 && sbx_sim_get(s, id) != NULL; left -= 0.2) {
            for (k = 0; k < 2; k++) {
                double nm = sbx_dist_nm(sbx_sim_get(s, id)->pos, r[k].threshold);
                nearest[k] = nm < nearest[k] ? nm : nearest[k];
            }
            play_step(s);
        }
        T_ASSERT(sbx_sim_get(s, id) == NULL); /* it landed there, and that is the end of it here */
        T_ASSERT(nearest[0] < 0.3 && nearest[1] > 2.0 * nearest[0]);
        sbx_apt_free(&twin);
    }
    sbx_sim_free(s);
}

void suite_sbx_planned(void)
{
    test_stays();
    test_worked();
    test_saved();
    test_flown();
}
