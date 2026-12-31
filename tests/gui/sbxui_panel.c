/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The panel of the aircraft selected, in every situation there is: aircraft at the invented airport XXDB
 * (tests/unit/nav_world.h) are brought into it by the real simulation. In each, everything that the panel and its menu
 * offer is said to a copy of the simulation, and none of it may be refused; what there is to press is counted; and
 * nothing is cut off. Then what a person does with it: numbers and a button in one breath, the menu by keyboard, the
 * way back to the airport. SBXUI_ONLY=panel runs this alone; SBXUI_SAY=1 prints also what is not offered although the
 * simulation would do it, and SBXUI_COUNT=1 how many controls each situation has. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench.h"
#include "desk.h"
#include "gui/input.h"
#include "gui/ui_sbxact.h"
#include "gui/ui_sbxnav.h"
#include "sbxui.h"
#include "sweatbox/cmd.h"
#include "sweatbox/fmstype.h"
#include "text/gui.h"
#include "text/sweatbox.h"
#include "../unit/nav_world.h"

static const char *shots;
static sbx_apt apt;
static const sbx_nav *nav;       /* the session's data, NULL: it has none */
static size_t refused;           /* by the server, in this window */
static unsigned char seen[2][SCA_STATES]; /* without and with navigation data */
static unsigned char pressed[256];        /* the commands that were tried, by their place in the table */

static ctl *tab(void) { return sbw_tab_state(bn_w, SBW_CONTROL); }

static void away(void) /* the mouse, to where nothing is */
{
    bn_move(600.0f, 420.0f);
    bn_frames(3);
}

/* ---- the session --------------------------------------------------------------------------- */

static void world(void)
{
    buf b;
    nav = nav_world();
    CHECK(nav != NULL);
    buf_init(&b, SBX_NAV_FILE_MAX);
    CHECK(sbx_nav_write(nav, &b) == 0);
    desk_shelve(V2_SBX_F_NAVDATA, "XXDB 2601", (const char *)b.p, b.len);
    CHECK(desk_navdata("XXDB 2601", 0) == 0);
    buf_free(&b);
    bn_wait(0.5);
}

static float scale = 1.0f; /* of the screen */

static int win_w = 1360, win_h = 800;

static void begin(int data)
{
    char err[200] = "";
    v2_sbx_session *s;
    bn_open(win_w, win_h, scale, "");
    refused = 0;
    desk_scene(0);
    desk_fly(1.0);
    CHECK(sbx_sim_set_airport(desk_sim(), &apt, err, sizeof err) == 0);
    s = &desk_session[0];
    gw_copy(s->icao, sizeof s->icao, apt.icao);
    gw_copy(s->airport, sizeof s->airport, apt.icao);
    gw_copy(s->name, sizeof s->name, "Lesson");
    desk_airport(&apt);
    bn_net(SBW_ONLINE, NULL);
    bn_wait(1.0);
    if (data)
        world();
}

static void end(void)
{
    bn_close();
    if (nav != NULL)
        sbx_nav_drop(nav);
    nav = NULL;
}

static void hear(void *ctx, const char *line) { gw_copy(ctx, 400, line); }

static uint32_t id_of(const char *cs)
{
    const sbx_ac *a = sbx_sim_find(desk_sim(), cs);
    CHECK(a != NULL);
    return a != NULL ? a->id : 0u;
}

/* Said to the simulation itself; "" for the session. */
static void sim(const char *cs, const char *line)
{
    char last[400] = "";
    int ok = sbx_sim_command(desk_sim(), cs[0] != '\0' ? id_of(cs) : 0u, line, hear, last) == 0;
    CHECK(ok);
    if (!ok)
        printf("%s: %s: %s\n", cs, line, last);
    bn_wait(1.2);
}

/* A new one: its callsign. */
static void add(const char *line, char cs[12])
{
    size_t i, j, was = sbx_sim_count(desk_sim());
    static char names[DESK_AC][12];
    for (i = 0; i < was; i++)
        gw_copy(names[i], 12, sbx_sim_at(desk_sim(), i)->callsign);
    sim("", line);
    cs[0] = '\0';
    for (i = 0; i < sbx_sim_count(desk_sim()); i++) {
        const char *z = sbx_sim_at(desk_sim(), i)->callsign;
        for (j = 0; j < was && strcmp(names[j], z) != 0; j++) {}
        if (j == was)
            gw_copy(cs, 12, z);
    }
    CHECK(cs[0] != '\0');
}

static void pick(const char *cs)
{
    const v2_sbx_aircraft *a = sbxc_by_callsign(sbw_box(bn_w), cs);
    CHECK(a != NULL);
    if (a != NULL)
        ctl_select(tab(), a->session, 0);
    bn_frames(3);
}

/* Said by the window, which remembers what an aircraft was told. */
static void say(const char *cs, const char *line)
{
    const v2_sbx_aircraft *a = sbxc_by_callsign(sbw_box(bn_w), cs);
    const sbx_ac *q;
    size_t i, bad = 0;
    CHECK(a != NULL);
    if (a == NULL)
        return;
    ctl_say(tab(), a->session, line);
    bn_wait(1.2);
    q = sbx_sim_find(desk_sim(), cs);
    for (i = 0; i < sizeof tab()->result; i++)
        bad += tab()->result[i] == 2;
    if (q == NULL || bad > refused)
        printf("%s: \"%s\" was refused\n", cs, line);
    CHECK(q != NULL && bad <= refused);
    refused = bad;
}

static const v2_sbx_aircraft *rec(const char *cs) { return sbxc_by_callsign(sbw_box(bn_w), cs); }

static int state_of(const char *cs)
{
    const v2_sbx_aircraft *a = rec(cs);
    sca_seen s;
    if (a == NULL)
        return SCA_NONE;
    ctl_seen(tab(), a, &s);
    return sca_state(&s);
}

/* Let it go on until it is in that situation, for so many seconds of the simulation at most. */
static int until(const char *cs, int state, int most)
{
    char last[400];
    int s;
    for (s = 0; s <= most; s++) {
        if (state_of(cs) == state)
            return 1;
        (void)sbx_sim_command(desk_sim(), 0, "skip 1", hear, last);
        sbx_sim_set_paused(desk_sim(), 0);
        bn_wait(1.05);
    }
    printf("%s: is %s (%d), not %d\n", cs, rec(cs) != NULL ? rec(cs)->status : "gone", state_of(cs), state);
    CHECK(state_of(cs) == state);
    return 0;
}

/* ---- would it be refused? ----------------------------------------------------------------------- */

static buf saved;
static sbx_ac after[2]; /* what became of it there, 2 seconds later, and a minute */

static int asks_more(const char *line) { return line[0] != '\0' && line[strlen(line) - 1u] == ' '; }

/* What stands for the dots of a line that asks for more: NULL, or several to try, the first that it takes. */
static const char *const *rest_of(const char *line)
{
    static const struct {
        const char *cmd;
        const char *with[14];
    } R[] = {{"push", {"", NULL}}, {"taxi", {"@s6", "@s5", "28r", "16", NULL}}, {"hs", {"16", "a1", "b1", "b2", "a2", "a", "b", "c", "c2", "10r", "28l", "10l", "28r", NULL}}, {"giveway", {"%other", NULL}}, {"follow", {"%other", NULL}},
             {"tspd", {"15", NULL}}, {"cto", {"250", NULL}}, {"ctopp", {"250", NULL}}, {"fh", {"250", NULL}}, {"tl", {"200", NULL}},
             {"tr", {"200", NULL}}, {"tld", {"30", NULL}}, {"trd", {"30", NULL}}, {"cm", {"4000", NULL}}, {"spd", {"210", "90", "70", NULL}},
             {"dct", {"xdb", "@s1", "28l", NULL}}, {"rate", {"1500", NULL}}, {"pd", {"3000", "9000", NULL}}, {"block", {"4000 6000", NULL}},
             {"mach", {".70", NULL}}, {"rte", {"xdb dct banor", NULL}}, {"then", {"xdb", "banor", NULL}}, {"via", {"ux14 banor", "ux14 lumix", "ux14 cav", "x7 cav", "x7 xdb", NULL}},
             {"int", {"xdb 280", NULL}}, {"radial", {"xdb 100 out", NULL}}, {"offset", {"r 5", NULL}}, {"arc", {"xdb 12 l", "xdb 40 l", "xdb 60 l", NULL}},
             {"depart", {"xdb 280", NULL}}, {"skipfix", {"%fix", NULL}}, {"sid", {"lumi1a 28l", NULL}}, {"star", {"lumi2r 28l", NULL}},
             {"rwy", {"28l", "10r", "28r", "10l", "16", "34", NULL}}, {"cfix", {"5000", "%fix 5000", NULL}}, {"hfix", {"xdb", NULL}}, {"efc", {"10", NULL}}, {"at", {"xdb fh 120", NULL}},
             {"report", {"xdb", NULL}}, {"app", {"i28l", "28l", NULL}}, {"expect", {"i28l", "28l", NULL}}, {"ptac", {"250 3000 i28l", "250 3000 28l", NULL}},
             {"loc", {"28l", NULL}}, {"visual", {"28l", NULL}}, {"circle", {"16", "34", "28r", NULL}}, {"sidestep", {"28r", "28l", NULL}},
             {"ps", {"1.5", NULL}}, {"lahso", {"16", "34", "28l", "10r", NULL}}, {"exit", {"b1", "a1", "b2", "a2", "c2", "b", NULL}},
             {"sq", {"3401", NULL}}, {"sqi", {"4306", NULL}}, {"say", {"ready", NULL}}, {"fp", {"a320 340 xxdb lumix xxla", NULL}},
             {"vp", {"c172 2500 xxdb dct xxla", NULL}}, {"remarks", {"request closed traffic", NULL}}, {"rename", {"EIN45P", NULL}},
             {"contact", {"119.6", NULL}}};
    static const char *const nothing[] = {"", NULL}, *const another[] = {"%other", NULL};
    const sbx_cmd *c = sbx_cmd_find(line, strcspn(line, " "));
    size_t i;
    if (strstr(line, " behind ") != NULL)
        return another;
    for (i = 0; c != NULL && i < sizeof R / sizeof *R; i++)
        if (strcmp(R[i].cmd, c->name) == 0)
            return R[i].with;
    return nothing;
}

/* All that can stand for the dots, with the names that belong to this aircraft. Returns how many. */
static size_t completions(const char *cs, const char *line, char out[40][40])
{
    const char *const *w = rest_of(line);
    const v2_sbx_aircraft *a = rec(cs);
    const v2_sbx_fms *f = a != NULL ? sbxc_fms(sbw_box(bn_w), a->session) : NULL;
    size_t n = 0;
    uint32_t i;
    for (; *w != NULL && n < 40u; w++)
        if (strncmp(*w, "%fix", 4) == 0) {
            for (i = 0; f != NULL && i < f->nleg && n < 40u; i++)
                if (!(f->leg[i].flags & V2_SBX_L_DONE) && sbn_named(&f->leg[i]) && f->leg[i].sec != 4)
                    snprintf(out[n++], 40, "%s%s", f->leg[i].name, *w + 4);
        } else if (strcmp(*w, "%other") == 0) {
            size_t k;
            for (k = 0; k < sbx_sim_count(desk_sim()) && n < 40u; k++)
                if (strcmp(sbx_sim_at(desk_sim(), k)->callsign, cs) != 0)
                    snprintf(out[n++], 40, "%s", sbx_sim_at(desk_sim(), k)->callsign);
        } else
            snprintf(out[n++], 40, "%s", *w);
    return n;
}

/* The line, which may have several commands and end in dots, said to a copy of the simulation as it is now. 1 it was obeyed. */
static int obeyed(const char *cs, const char *line, int later, char why[400])
{
    static char w[40][40];
    int ok = 0, open = line[0] != '\0' && line[strlen(line) - 1u] == ' ';
    size_t i, n = open ? completions(cs, strrchr(line, ';') != NULL ? strrchr(line, ';') + 2 : line, w) : 1u;
    for (i = 0; i < n && !ok; i++) {
        sbx_sim_config c;
        sbx_sim *q;
        const sbx_ac *a;
        char err[200] = "", all[300], one[V2_SBX_LINE_MAX + 1], to[16];
        const char *p = all;
        gm_str z;
        gm_str_init(&z, all, sizeof all);
        gm_str_puts(&z, line);
        gm_str_puts(&z, open ? w[i] : "");
        memset(&c, 0, sizeof c);
        c.seed = 7;
        q = sbx_sim_new(&c);
        if (nav != NULL)
            sbx_sim_set_nav(q, nav, "XXDB 2601");
        CHECK(sbx_sim_load(q, slice_make(saved.p, saved.len), err, sizeof err) == 0);
        sbx_sim_set_utc(q, 43200);
        gw_copy(to, sizeof to, cs);
        ok = 1;
        while (ok && sct_next(&p, to, one, sizeof one, err, sizeof err) == 1) {
            a = sbx_sim_find(q, cs);
            why[0] = '\0';
            ok = a != NULL && sbx_sim_command(q, a->id, one, hear, why) == 0;
        }
        memset(after, 0, sizeof after);
        if (ok && later && sbx_sim_command(q, 0, "skip 2", hear, err) == 0 && (a = sbx_sim_find(q, cs)) != NULL)
            after[0] = *a;
        if (ok && later && sbx_sim_command(q, 0, "skip 60", hear, err) == 0 && (a = sbx_sim_find(q, cs)) != NULL)
            after[1] = *a;
        sbx_sim_free(q);
    }
    return ok;
}

/* What only the simulation knows, so that what is offered can still be refused: which runway one that is just leaving another leaves from,
 * what is beside a stand, what a published procedure and the crossing runway allow, that it turns a circle already, or has just begun to
 * turn to final, that what it waited for has come. Situations of chance get there (by_chance). */
static int chance;
static int cannot_know(const char *cs, const char *line)
{
    static const char *const Z[] = {"cross ", "push", "offset ", "dvia", "lahso ", "ml3", "mr3", "atx", "msa", "mna"};
    size_t i;
    for (i = 0; chance && i < sizeof Z / sizeof *Z; i++)
        if (strncmp(line, Z[i], strlen(Z[i])) == 0)
            return 1;
    if (strcmp(line, "giveway ") == 0 || (strcmp(line, "follow ") == 0 && rec(cs)->on_ground))
        return 1; /* whether their ways meet is seen when one is named (to_come) */
    return strcmp(line, "via ") == 0; /* an airway is right for the fix that the plan ends at, or for none there is */
}

/* The form for the IFR clearance, as it opens there: what it sends when nothing is typed. */
static const char *as_it_opens(const char *cs)
{
    static char line[400];
    const v2_sbx_aircraft *a = rec(cs);
    scl_seen s;
    scl_form f;
    sbx_clearance says;
    sbx_clr_bad bad;
    int field, rc;
    s.a = a;
    s.f = a->fms != 0 ? sbxc_fms(sbw_box(bn_w), a->session) : NULL;
    s.here = "XXDB";
    s.set = nav;
    s.no_data = nav == NULL;
    s.trans_ft = 5000;
    CHECK(scl_may(a));
    scl_of(&s, &f);
    rc = scl_line(&f, &f, &s, line, sizeof line, &says, &bad, &field);
    CHECK(rc != SCL_WRONG || bad.why == SBX_CLR_SID_RUNWAY); /* it filed another one, and the form says so */
    return rc == SCL_OK ? line : "";
}

static void offered(const char *name, const char *cs, const sca_action *form)
{
    sca_action filled = *form;
    const sca_action *a = &filled;
    const sbx_cmd *c;
    char why[400] = "";
    int ok;
    if (a->what == SCA_CLEARANCE)
        gw_copy(filled.line, sizeof filled.line, as_it_opens(cs));
    c = sbx_cmd_find(a->line, strcspn(a->line, " ;"));
    ok = a->what == SCA_ENTERS || a->what == SCA_PLAN || (a->what == SCA_CLEARANCE && a->line[0] == '\0') || strcmp(a->line, "info") == 0 ||
         obeyed(cs, a->line, 0, why); /* `info` is the desk's */
    CHECK(ok || cannot_know(cs, a->line));
    if (!ok && !cannot_know(cs, a->line))
        printf("%s: \"%s\" (%s) is offered, and refused: %s\n", name, a->label, a->line, why);
    if (ok && c != NULL && (size_t)(c - sbx_cmd_at(0)) < sizeof pressed)
        pressed[c - sbx_cmd_at(0)] = 1;
}

static int told(const sbx_ac *q, int which, double kt)
{
    int joined = q->app_cleared && q->lnav == LNAV_ON; /* it was beside the final: no heading any more */
    return (!(which & SCA_HDG) || joined || fabs(q->want_hdg - 250.0) < 1.0) && (!(which & SCA_ALT) || fabs(q->want_alt - 4000.0) < 1.0) &&
           (!(which & SCA_SPD) || fabs(q->want_kt - kt) < 1.0);
}

/* The numbers that a button names, 250, 4000 and kt, are what it is told afterwards, whatever else was said in the same breath: soon, or
 * when it is off the ground and high enough to turn. */
static void is_told(const char *name, const char *cs, const sca_action *a, int which, double kt)
{
    char why[400] = "";
    int ok;
    offered(name, cs, a);
    if (!obeyed(cs, a->line, 1, why))
        return;
    ok = told(&after[0], which, kt) || told(&after[1], which, kt) || after[0].on_ground; /* it was about to land */
    CHECK(ok);
    if (!ok)
        printf("%s: \"%s\" (%s) becomes heading %.0f, %.0f ft, %.0f kt: %s, %s; heading %.0f, %.0f ft, %.0f kt: %s, %s\n", name, a->label, a->line, after[0].want_hdg, after[0].want_alt,
               after[0].want_kt, after[0].status, after[0].todo, after[1].want_hdg, after[1].want_alt, after[1].want_kt, after[1].status, after[1].todo);
}

/* This mixture of numbers: 1 a heading, 2 an altitude, 4 a speed. */
static sca_numbers mixture(const v2_sbx_aircraft *a, size_t k)
{
    sca_numbers num;
    memset(&num, 0, sizeof num);
    gw_copy(num.hdg, sizeof num.hdg, k & 1u ? "250" : "");
    gw_copy(num.alt, sizeof num.alt, k & 2u ? "4000" : "");
    gw_copy(num.spd, sizeof num.spd, k & 4u ? (a->helo ? "60" : a->weight == 'S' ? "95" : "200") : "");
    return num;
}

/* The lists of the flight plan's part: a procedure with a way into it says its numbers, too. */
static void procedures(const char *name, const char *cs, const sca_seen *s)
{
    static const struct { const char *cmd, *id, *way, *rest; } P[] = {
        {"app", "i28l", "vectors", ""}, {"app", "i28l", "nolda", ""}, {"app", "i28l", "", ""}, {"expect", "i28l", "vectors", ""}, {"expect", "i28l", "nolda", ""},
        {"star", "lumi2r", "lumix", "28l"}, {"star", "lumi2r", "", "28l"}};
    sca_numbers num;
    sca_action b;
    char ask[16];
    size_t i, k;
    int which;
    for (i = 0; i < sizeof P / sizeof *P; i++) {
        snprintf(ask, sizeof ask, "%s ", P[i].cmd);
        if (!sca_can(s, ask))
            continue;
        for (k = 0; k < 8; k++) {
            num = mixture(s->a, k);
            which = sca_procedure(s, P[i].cmd, P[i].id, P[i].way, P[i].rest, "ILS 28L", &num, &b);
            CHECK((which & SCA_HDG) == 0 || strcmp(P[i].way, "vectors") == 0);
            is_told(name, cs, &b, which, atof(num.spd));
        }
    }
}

/* Everything that is offered, alone and with numbers in every mixture that goes along. */
static void nothing_refused(const char *name, const char *cs)
{
    static sca_action all[SCA_ALL + 1u];
    sca_action v[SCA_BUTTONS + 5u], b;
    sca_numbers num;
    sca_seen s;
    size_t n, m, i, k;
    int which;
    char back[24], why[400];
    buf_free(&saved);
    buf_init(&saved, 32u << 20);
    CHECK(sbx_sim_save(desk_sim(), &saved) == 0);
    bn_frames(4); /* the window has the same */
    ctl_seen(tab(), rec(cs), &s);
    n = sca_all(&s, all, SCA_ALL + 1u);
    CHECK(n > 0 && n <= SCA_ALL);
    m = sca_actions(&s, v);
    m += (size_t)sca_go_around(&s, &v[m]);
    m += sca_landings(&s, &v[m]);
    for (which = 0; which < SCA_ROWS; which++) { /* what can be chosen about its circuit: all but what it does already */
        static sca_action c[SCA_CHOICES];
        k = sca_circuit(&s, which, c);
        CHECK(k <= SCA_CHOICES);
        for (i = 0; i < k; i++)
            if (c[i].kind != SCT_ON)
                offered(name, cs, &c[i]);
    }
    for (i = 0; i < n + m; i++) { /* the menu, and the panel */
        const sca_action *a = i < n ? &all[i] : &v[i - n];
        offered(name, cs, a);
        for (k = 1; k < 8 && a->takes != 0; k++) {
            num = mixture(s.a, k);
            which = sca_with(&s, a, &num, &b);
            if (which != 0)
                is_told(name, cs, &b, which, atof(num.spd));
        }
    }
    if (s.a->rules == 'I' && !s.a->on_ground && s.nav != NULL)
        procedures(name, cs, &s);
    for (k = 1; k < 8; k++) {
        num = mixture(s.a, k);
        which = sca_say_numbers(&s, &num, 0, &b);
        if (which != 0)
            is_told(name, cs, &b, which, atof(num.spd));
    }
    for (k = 1; k < 8; k *= 2)
        if (sca_assigned(&s, (int)k, back) >= 0 && back[0] != '\0') {
            memset(&b, 0, sizeof b);
            gw_copy(b.line, sizeof b.line, back);
            offered(name, cs, &b);
        }
    if (getenv("SBXUI_SAY") != NULL)
        for (i = 0; i < sbx_cmd_count(); i++) {
            const sbx_cmd *c = sbx_cmd_at(i);
            char line[40];
            if (!(c->flags & SBX_C_AIRCRAFT) || (c->flags & SBX_C_DESK) || c->group == SBX_G_DEBUG)
                continue;
            snprintf(line, sizeof line, "%s%s", c->name, c->params[0] != '\0' && c->params[0] != '[' ? " " : "");
            if (!sca_can(&s, line) && obeyed(cs, line, 0, why))
                printf("%s: \"%s\" would be obeyed, and is not offered\n", name, line);
        }
}

/* ---- by chance ------------------------------------------------------------------------------------- */

static uint32_t dice;

static size_t throw_(size_t n)
{
    dice ^= dice << 13;
    dice ^= dice >> 17;
    dice ^= dice << 5;
    return n > 0 ? dice % n : 0;
}

/* Is it the same after a save? (A taxi route is planned anew then, and an aircraft for which that fails stands there ready to taxi.) */
static int kept(const char *cs)
{
    char err[200] = "";
    sbx_sim_config c;
    sbx_sim *q;
    const sbx_ac *a;
    int same;
    buf_free(&saved);
    buf_init(&saved, 32u << 20);
    CHECK(sbx_sim_save(desk_sim(), &saved) == 0);
    memset(&c, 0, sizeof c);
    c.seed = 7;
    q = sbx_sim_new(&c);
    if (nav != NULL)
        sbx_sim_set_nav(q, nav, "XXDB 2601");
    CHECK(sbx_sim_load(q, slice_make(saved.p, saved.len), err, sizeof err) == 0);
    a = sbx_sim_find(q, cs);
    same = a != NULL && a->st == rec(cs)->st && strcmp(a->hold_short, rec(cs)->hold_short) == 0;
    if (!same)
        printf("sbxui: panel: %s, and after a save: %s\n", rec(cs)->status, a != NULL ? a->status : "gone");
    sbx_sim_free(q);
    return same;
}

/* What it does after these is in no field of its record, only in its status, in words: circles that it turns, the runway that it
 * circles or changes to, what it will do by itself in a moment. */
static int says_all(const char *line)
{
    static const char *const Z[] = {"orbit", "ml3", "mr3", "circle ", "sidestep ", "at ", "in "};
    size_t i;
    for (i = 0; i < sizeof Z / sizeof *Z && strncmp(line, Z[i], strlen(Z[i])) != 0; i++) {}
    return i == sizeof Z / sizeof *Z;
}

/* Some aircraft are told this and that of what the panel and its menu offer. Whatever comes of it, what is offered then is not
 * refused, and the numbers that a button names are what the aircraft is told. */
static void by_chance(int data, uint32_t seed, int steps)
{
    static const char *const NEW[2][8] = {{"add i l j @s1 a320", "add i l j 28r 9 a320", "add i l j -100 14 5000 a320", "add v s p -190 6 1500 c172",
                                           "add v s h -200 3 1000 r44", "add v s p @s2 c172", "add v s p 16 4 c172", "add i l j -10 25 9000 b738"},
                                          {"add i l j @s1 a320", "add i l j 28r 9 a320", "add i l j LUMIX 9000 a320", "add v s p -190 6 1500 c172",
                                           "add v s h -200 3 1000 r44", "add v s p @s2 c172", "add i l j NOLDA 4000 b738", "add i l j GERPA 5000 a320"}};
    static sca_action all[SCA_ALL];
    static char w[40][40];
    char cs[8][12], name[120], why[400], line[300];
    sca_seen s;
    int i, k;
    size_t n, j;
    dice = seed * 2654435769u + 1u;
    chance = 1;
    begin(data);
    for (i = 0; i < 8; i++)
        add(NEW[data][i], cs[i]);
    if (data)
        sim(cs[2], "star lumi2r.lumix 28l");
    for (i = 0; i < steps; i++) {
        k = (int)throw_(8);
        if (sbx_sim_find(desk_sim(), cs[k]) == NULL || rec(cs[k]) == NULL)
            add(NEW[data][k], cs[k]);
        buf_free(&saved);
        buf_init(&saved, 32u << 20);
        CHECK(sbx_sim_save(desk_sim(), &saved) == 0);
        ctl_seen(tab(), rec(cs[k]), &s);
        n = sca_all(&s, all, SCA_ALL);
        j = throw_(n);
        if (n > 0 && strcmp(all[j].line, "del") != 0 && all[j].what != SCA_ENTERS && all[j].what != SCA_PLAN && all[j].what != SCA_CLEARANCE && strncmp(all[j].line, "rename", 6) != 0 && says_all(all[j].line)) {
            size_t open = asks_more(all[j].line) ? completions(cs[k], all[j].line, w) : 0;
            snprintf(line, sizeof line, "%s%s", all[j].line, open > 0 ? w[throw_(open)] : "");
            if (obeyed(cs[k], line, 0, why))
                say(cs[k], line);
        }
        snprintf(line, sizeof line, "skip %u", 1u + (unsigned)throw_(throw_(3) == 0 ? 180 : 25));
        sbx_sim_set_paused(desk_sim(), 0);
        sim("", line);
        sbx_sim_set_paused(desk_sim(), 1); /* the window and the copy that is asked know the same moment */
        bn_wait(1.2);
        if (rec(cs[k]) == NULL)
            continue;
        snprintf(name, sizeof name, "seed %u, %d (%.60s)", (unsigned)seed, i, rec(cs[k])->status);
        if (kept(cs[k]))
            nothing_refused(name, cs[k]);
    }
    chance = 0;
    end();
}

/* Anybody at all: presses on whatever says something, keys and words, while the session goes on: time passes, the aircraft selected is
 * deleted, renamed or told something by somebody else, before the button goes down, while it is down and after. Whatever is sent is for
 * the aircraft that was selected before, or for the one in whose row the button is. */
static void something_happens(size_t what)
{
    char line[40], last[400] = "";
    const v2_sbx_aircraft *a = ctl_sel(tab());
    const sbx_ac *q = a != NULL ? sbx_sim_find(desk_sim(), a->callsign) : NULL;
    snprintf(line, sizeof line, "skip %u", 1u + (unsigned)throw_(60));
    if (what == 0 || q != NULL) /* it can be refused: that is all the same here */
        (void)sbx_sim_command(desk_sim(), what == 0 ? 0u : q->id, what == 0 ? line : what == 1 ? "del" : what == 2 ? "hold" : "rename ZZZ99Z", hear, last);
}

static uint64_t with_button[DESK_AC]; /* the aircraft whose row has a button that says this */
static size_t nwith;

static void buttons_that_say(const char *label)
{
    const sbxc_view *v = tab()->v;
    sca_action a;
    size_t i;
    for (nwith = i = 0; i < v->nac; i++)
        if (ctl_first(tab(), v->ac[i].session, &a) && strcmp(a.label, label) == 0)
            with_button[nwith++] = v->ac[i].session;
}

/* That line was sent for the aircraft that was selected, or for one in whose row that button was. */
static int for_the_right_one(const char *sent, uint64_t sel)
{
    const sbxc_view *v = tab()->v;
    const char *to = strstr(sent, ": ");
    size_t i, k;
    if (to == NULL) /* for the session */
        return 1;
    for (i = 0; i < v->nac; i++)
        if (strlen(v->ac[i].callsign) == (size_t)(to - sent) && strncmp(v->ac[i].callsign, sent, (size_t)(to - sent)) == 0)
            break;
    if (i == v->nac || v->ac[i].session == sel) /* or it was deleted then */
        return 1;
    for (k = 0; k < nwith && with_button[k] != v->ac[i].session; k++) {}
    return k < nwith;
}

static void by_anybody(int data, uint32_t seed, int steps)
{
    static const char *const NEW[] = {"add i l j 28r 9 a320", "add i l j -100 14 5000 a320", "add v s p -190 6 1500 c172", "add v s p 16 4 c172", "add i l j -10 25 9000 b738"};
    static const char *const WORDS[] = {"250", "3000", "fh 120", "taxi ", "left c", "-", "land", "dct ", "; ", "99999"};
    static const int KEYS[] = {NK_KEY_ENTER, NK_KEY_UP, NK_KEY_DOWN, NK_KEY_TAB, NK_KEY_BACKSPACE};
    char cs[12], under[256];
    int i, k, n, sent;
    dice = seed * 2654435769u + 1u;
    begin(data);
    bn_resize(seed & 1u ? 1360 : 1024, seed & 1u ? 800 : 640);
    for (i = 0; i < steps; i++) {
        size_t what = throw_(12), when = throw_(9);
        uint64_t was;
        bn_text x;
        if (sbx_sim_count(desk_sim()) < 6u)
            add(NEW[throw_(sizeof NEW / sizeof *NEW)], cs);
        bn_wait(throw_(3) ? 0.6 : 0.1);
        was = tab()->sel;
        gw_copy(under, sizeof under, "");
        nwith = 0;
        sent = desk_sent();
        if (what < 9) {
            for (n = 0; bn_find("", 0, n, NULL); n++) {}
            k = (int)throw_((size_t)n);
            if (!bn_find("", 0, k, &x) || x.r.y < 42.0f) /* not the tabs, nor the session */
                continue;
            gw_copy(under, sizeof under, x.text);
            buttons_that_say(under);
            bn_move(x.r.x + x.r.w / 2.0f, x.r.y + x.r.h / 2.0f);
            bn_frames(2);
            for (k = 0; k < 4; k++) {
                if (when == (size_t)k) {
                    something_happens(throw_(4));
                    bn_frames(1 + (int)throw_(20));
                }
                if (k < 2 || (k == 2 && throw_(4) == 0)) /* a double click, too */
                    bn_press(0, k != 1);
                bn_frames(1);
            }
            bn_press(0, 0);
        } else if (what == 9)
            bn_type(WORDS[throw_(sizeof WORDS / sizeof *WORDS)]);
        else if (what == 10)
            bn_key(KEYS[throw_(sizeof KEYS / sizeof *KEYS)]);
        else
            bn_chord(throw_(3) ? GK_ESC : GK_F1 + 1, 0);
        bn_frames(6);
        for (k = sent; k < desk_sent(); k++) {
            int right = for_the_right_one(desk_line(k), was);
            if (!right)
                printf("seed %u, %d: a press on \"%s\" sent %s\n", (unsigned)seed, i, under, desk_line(k));
            CHECK(right);
        }
    }
    end();
}

/* ---- one situation ---------------------------------------------------------------------------------- */

static void shot(const char *name, int wide)
{
    char z[600];
    const struct nk_rect all = bn_window();
    const float side = all.w < 1100.0f ? 270.0f : 300.0f;
    int cut = bn_cut_text(), crossed = bn_crossed(), ragged = bn_ragged(nk_rect(all.w - side, 41.0f, side, all.h - 81.0f), GW_EDGE);
    if (cut || crossed || ragged)
        printf("%s-%d: %d cut, %d crossed, %d rows out of line\n", name, wide, cut, crossed, ragged);
    CHECK(cut == 0 && crossed == 0 && ragged == 0);
    if (shots == NULL)
        return;
    snprintf(z, sizeof z, "%s/panel-%s-%d.png", shots, name, wide);
    (void)bn_shot(z);
}

/* The button that says it is on the panel. */
static int there(const sca_action *a)
{
    bn_text x;
    return bn_find(asks_more(a->line) || a->what == SCA_ENTERS ? bn_ask(a->label) : a->label, 1, 0, &x);
}

/* The most buttons and fields that there may be, the head and the foot with them, and those in the circuit, where four rows say what it
 * flies there; a row that one chooses from is one, and so are a number and its cross. Texts that can be clicked are two: the squawk, and the last instruction. */
#define MOST 14 /* the heading of the flight plan and its text are two of them, with every aircraft */
#define MOST_ROUND 18

static void look(const char *name, const char *cs, int state)
{
    sca_action v[SCA_BUTTONS];
    const ctl_act *p = tab()->act;
    sca_seen s;
    size_t n, i, first = 0;
    bn_text last;
    int is;
    CHECK(rec(cs) != NULL);
    if (rec(cs) == NULL)
        return;
    pick(cs);
    away();
    bn_wait(0.5);
    is = state_of(cs);
    if (is != state)
        printf("%s: is %d (%s), not %d\n", name, is, rec(cs)->status, state);
    CHECK(is == state);
    seen[nav != NULL][is] = 1;
    ctl_seen(tab(), rec(cs), &s);
    n = sca_actions(&s, v);
    CHECK(n <= SCA_BUTTONS && (n > 0 || s.a->helo)); /* a helicopter that leaves the ground, or comes down to it, does only that */
    for (i = 0; i < n; i++)
        first += v[i].kind == SCT_FIRST;
    CHECK(first <= 1);
    CHECK(p->controls <= (rec(cs)->circuit_nm10 > 0 ? MOST_ROUND : MOST) && p->words <= 2);
    if (getenv("SBXUI_COUNT") != NULL || p->controls > MOST_ROUND)
        printf("%-28s %2d controls, %2d with each choice of a row, %d texts, %u buttons, first: %s\n", name, p->controls, p->singles, p->words, (unsigned)n,
               first ? v[0].label : "-");
    for (i = 0; i < n; i++) /* all are there, no wheel is needed, and none has its command written on it */
        CHECK(there(&v[i]));
    CHECK(bn_find(bn_ask(T(gui_sweatbox_aircraft_more)), 1, 0, &last) && fabsf(last.r.x + last.r.w / 2.0f - 1210.0f) < 1.0f); /* in the middle, as on the others */
    shot(name, 1360);
    bn_resize(1024, 640);
    bn_frames(4);
    for (i = 0; i < n; i++)
        CHECK(there(&v[i]));
    shot(name, 1024);
    bn_resize(1360, 800);
    bn_frames(4);
    nothing_refused(name, cs);
}

static int offers(const char *cs, const char *line, sca_action *out)
{
    static sca_action all[SCA_ALL];
    sca_seen s;
    size_t n, i;
    ctl_seen(tab(), rec(cs), &s);
    n = sca_all(&s, all, SCA_ALL);
    for (i = 0; i < n; i++)
        if (strcmp(all[i].line, line) == 0) {
            *out = all[i];
            return 1;
        }
    return 0;
}

/* ---- the situations --------------------------------------------------------------------------------------- */

static const char *with(const char *name) /* by the data that it has */
{
    static char z[60];
    snprintf(z, sizeof z, "%s%s", name, nav != NULL ? "" : "-no-data");
    return z;
}

/* A jet from its stand into the air. */
static void departure(void)
{
    char cs[12], o[12];
    add("add i l j @s1 a320", cs);
    look(with("parked"), cs, SCA_PARKED);
    say(cs, "push");
    CHECK(until(cs, SCA_PUSHED, 5));
    look(with("pushing"), cs, SCA_PUSHED);
    CHECK(until(cs, SCA_STANDS, 200));
    look(with("pushed-back"), cs, SCA_STANDS);
    say(cs, "taxi 28l");
    CHECK(until(cs, SCA_TAXIES, 5));
    sim("", "skip 6");
    look(with("taxiing"), cs, SCA_TAXIES);
    say(cs, "hold");
    look(with("told-to-hold"), cs, SCA_HELD);
    say(cs, "res");
    CHECK(until(cs, SCA_CROSSES, 600));
    look(with("crossing"), cs, SCA_CROSSES);
    if (nav == NULL) { /* another behind it */
        add("add i l j @s1 b738", o);
        say(o, "taxi 28l");
        CHECK(until(o, SCA_BEHIND, 600));
        look("behind-another", o, SCA_BEHIND);
        sim(o, "del");
    }
    say(cs, "cross 16");
    CHECK(until(cs, SCA_TAXIES, 5));
    look(with("taxiing-last"), cs, SCA_TAXIES);
    if (nav == NULL) { /* told to line up while it taxies: it can still be stopped before the line */
        say(cs, "pos");
        look("told-to-line-up", cs, SCA_TAXIES);
        say(cs, "hs");
    }
    CHECK(until(cs, SCA_READY, 600));
    look(with("holding-short"), cs, SCA_READY);
    say(cs, "pos");
    CHECK(until(cs, SCA_LINED_UP, 200));
    sim("", "skip 20");
    look(with("lined-up"), cs, SCA_LINED_UP);
    say(cs, "cto");
    CHECK(until(cs, SCA_TAKES_OFF, 5));
    sim("", "skip 8");
    look(with("take-off-roll"), cs, SCA_TAKES_OFF);
    CHECK(until(cs, SCA_CLIMBS, 200));
    look(with("climbing-out"), cs, SCA_CLIMBS);
    sim("", "skip 60");
    look(with("climbing"), cs, SCA_CLIMBS);
    say(cs, "fh 300; cm 7000; spd 250");
    look(with("climbing-by-heading"), cs, SCA_CLIMBS);
    sim(cs, "del");
}

/* A jet that lands, by itself. */
static void landing(void)
{
    char cs[12];
    add("add i l j 28l 6 a320", cs);
    look(with("final"), cs, SCA_FINAL);
    say(cs, "ga");
    sim("", "skip 25");
    look(with("going-around"), cs, SCA_MISSED);
    sim(cs, "del");
    add("add i l j 28l 3 a320", cs);
    CHECK(until(cs, SCA_LANDED, 200));
    look(with("landing-roll"), cs, SCA_LANDED);
    CHECK(until(cs, SCA_CLEAR, 200));
    look(with("clear"), cs, SCA_CLEAR);
    sim(cs, "del");
}

/* An aircraft by instruments that no plan leads: where there is no navigation data, all are so. */
static void vectors(void)
{
    char cs[12], o[12];
    add("add i l j 28r 10 a320", o); /* one to follow */
    add("add i l j -100 18 5000 a320", cs);
    look(with("vectors"), cs, SCA_VECTORS);
    say(cs, "fh 200; cm 3000; spd 210");
    look(with("vectors-told"), cs, SCA_VECTORS);
    if (nav == NULL) {
        say(cs, "app 28l");
        CHECK(state_of(cs) == SCA_APPROACH || state_of(cs) == SCA_VECTORS || state_of(cs) == SCA_FINAL);
        look("cleared-no-data", cs, state_of(cs));
    }
    sim(cs, "del");
    sim(o, "del");
}

/* By a flight plan. */
static void plans(void)
{
    char cs[12];
    add("add i l j LUMIX 11000 a320", cs);
    look("arrival", cs, SCA_VECTORS); /* nothing leads it yet */
    say(cs, "star lumi2r.lumix 28l");
    sim("", "skip 30");
    look("arrival-star", cs, SCA_ARRIVES);
    say(cs, "dvia");
    look("arrival-via", cs, SCA_ARRIVES);
    say(cs, "cm 7000; spd 230");
    look("arrival-told", cs, SCA_ARRIVES);
    say(cs, "hhere");
    look("holding", cs, SCA_HOLDS);
    say(cs, "xhold");
    say(cs, "fh 100");
    look("arrival-off-plan", cs, SCA_VECTORS);
    sim(cs, "del");
    add("add i l j NOLDA 3000 a320", cs);
    say(cs, "app i28l nolda");
    look("cleared-ils", cs, SCA_APPROACH);
    CHECK(until(cs, SCA_FINAL, 600));
    look("final-ils", cs, SCA_FINAL);
    say(cs, "missed");
    look("missed", cs, SCA_MISSED);
    sim(cs, "del");
    add("add i l j NOLDA 3000 a320", cs);
    say(cs, "app i28l nolda");
    CHECK(until(cs, SCA_FINAL, 600));
    say(cs, "fh 180");
    look("final-off-plan", cs, SCA_VECTORS);
    sim(cs, "del");
    /* one that passes by */
    add("add i l j SOKRA 24000 a320", cs);
    say(cs, "fp a320 240 xxna sokra dct lumix dct pelix xxnb");
    say(cs, "rte lumix dct pelix");
    look("en-route", cs, SCA_ENROUTE);
    say(cs, "fh 120");
    look("en-route-off-plan", cs, SCA_ENROUTE);
    sim(cs, "del");
}

/* A light aircraft by sight: from its stand, round the circuit, and out. */
static void by_sight(void)
{
    char cs[12];
    sca_action a;
    add("add v s p @s2 c172", cs);
    look(with("vfr-parked"), cs, SCA_PARKED);
    say(cs, "taxi 28l");
    CHECK(until(cs, SCA_CROSSES, 900));
    say(cs, "res");
    CHECK(until(cs, SCA_READY, 900));
    look(with("vfr-holding-short"), cs, SCA_READY);
    say(cs, "pos");
    CHECK(until(cs, SCA_LINED_UP, 200));
    sim("", "skip 20");
    look(with("vfr-lined-up"), cs, SCA_LINED_UP);
    say(cs, "ctomlt");
    CHECK(until(cs, SCA_V_CLIMBS, 300));
    look(with("vfr-climbing"), cs, SCA_V_CLIMBS);
    CHECK(until(cs, SCA_CROSSWIND, 400));
    sim("", "skip 12");
    look(with("vfr-crosswind"), cs, SCA_CROSSWIND);
    CHECK(until(cs, SCA_DOWNWIND, 400));
    sim("", "skip 15");
    look(with("vfr-downwind"), cs, SCA_DOWNWIND);
    if (nav == NULL) {
        int i;
        say(cs, "ext");
        for (i = 0; i < 40 && !offers(cs, "tb", &a); i++)
            sim("", "skip 5");
        look("vfr-downwind-later", cs, SCA_DOWNWIND);
        say(cs, "m2");
        look("vfr-turns-270", cs, SCA_DOWNWIND);
        say(cs, "no270");
        sim("", "skip 20");
        say(cs, "tb");
    }
    CHECK(until(cs, SCA_BASE, 600));
    look(with("vfr-base"), cs, SCA_BASE);
    sim("", "skip 15");
    look(with("vfr-base-later"), cs, state_of(cs));
    CHECK(until(cs, SCA_V_FINAL, 400));
    look(with("vfr-final"), cs, SCA_V_FINAL);
    say(cs, "sg 30");
    CHECK(until(cs, SCA_STOPPED, 400));
    look(with("stopped"), cs, SCA_STOPPED);
    sim(cs, "del");
    add("add v s p @s2 c172", cs);
    say(cs, "taxi 28l");
    CHECK(until(cs, SCA_CROSSES, 900));
    say(cs, "res");
    CHECK(until(cs, SCA_READY, 900));
    say(cs, "cto");
    CHECK(until(cs, SCA_V_CLIMBS, 300));
    look(with("vfr-leaving"), cs, SCA_V_CLIMBS);
    sim("", "skip 60");
    look(with("vfr-leaving-later"), cs, SCA_V_CLIMBS);
    sim(cs, "del");
    add("add v s p -190 6 1500 c172", cs);
    look(with("vfr-flying"), cs, SCA_V_FLIES);
    say(cs, "fh 020; cm 2000");
    look(with("vfr-flying-told"), cs, SCA_V_FLIES);
    say(cs, nav != NULL ? "at xdb fh 120" : "fph");
    look(with("vfr-flying-waits"), cs, SCA_V_FLIES);
    sim(cs, "del");
    add("add v s p 10r 8 c172", cs); /* far out, and a runway crosses the one that it lands on */
    look(with("vfr-final-far"), cs, SCA_V_FINAL);
    sim(cs, "del");
}

static void helicopter(void)
{
    char cs[12];
    add("add v s h @s3 r44", cs);
    look(with("helicopter-parked"), cs, SCA_PARKED);
    say(cs, "ctopp");
    sim("", "skip 3");
    look(with("helicopter-lifts"), cs, state_of(cs));
    sim("", "skip 40");
    look(with("helicopter-climbs"), cs, state_of(cs));
    sim(cs, "del");
    add("add v s h -200 3 1000 r44", cs);
    look(with("helicopter-flying"), cs, SCA_V_FLIES);
    say(cs, "land @s4");
    CHECK(until(cs, SCA_SPOT, 400));
    look(with("helicopter-lands"), cs, SCA_SPOT);
    sim(cs, "del");
}

/* Every aircraft to land behind every other one: whom the panel names, the simulation takes. *miss: it takes one that is not offered. */
static int all_pairs(int *miss)
{
    size_t i, j, n = sbx_sim_count(desk_sim());
    int yes = 0;
    buf_free(&saved);
    buf_init(&saved, 32u << 20);
    CHECK(sbx_sim_save(desk_sim(), &saved) == 0);
    bn_frames(4);
    for (i = 0; i < n; i++) {
        const sbx_ac *me = sbx_sim_at(desk_sim(), i);
        sca_seen s;
        if (rec(me->callsign) == NULL || me->on_ground)
            continue;
        ctl_seen(tab(), rec(me->callsign), &s);
        for (j = 0; j < n; j++) {
            const sbx_ac *o = sbx_sim_at(desk_sim(), j);
            char line[40], why[400] = "";
            int may, ok;
            if (rec(o->callsign) == NULL)
                continue;
            snprintf(line, sizeof line, "follow %s", o->callsign);
            may = sca_may_land_behind(&s, rec(o->callsign));
            ok = obeyed(me->callsign, line, 0, why);
            CHECK(may == sca_can(&s, line));
            CHECK(ok || !may);
            if (may && !ok)
                printf("%s (%s): \"%s\" (%s) is offered, and refused: %s\n", me->callsign, me->status, line, o->status, why);
            if (ok && !may && getenv("SBXUI_SAY") != NULL)
                printf("%s (%s): \"%s\" (%s, runway %s) would be obeyed, and is not offered\n", me->callsign, me->status, line, o->status, o->runway);
            yes += may;
            *miss += ok && !may;
        }
    }
    return yes;
}

/* "Number two, follow EIN123". */
static void number_two(void)
{
    char cs[12], o[12], third[12], x[12];
    sca_action a;
    int i, yes = 0, miss = 0;
    add("add v s p 28l 4 c172", cs);
    say(cs, "erd 28l");
    CHECK(until(cs, SCA_DOWNWIND, 400));
    CHECK(!offers(cs, "follow ", &a)); /* there is nobody */
    add(nav != NULL ? "add i l j NOLDA 3000 a320" : "add i l j 28l 7 a320", o);
    if (nav != NULL) {
        CHECK(!offers(cs, "follow ", &a)); /* nobody cleared it for an approach */
        say(o, "app i28l nolda");
        CHECK(rec(o)->app_cleared == 1);
    }
    look(with("vfr-number-two"), cs, SCA_DOWNWIND);
    CHECK(offers(cs, "follow ", &a) && there(&a));
    bn_wait(0.5);
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_follow))));
    bn_wait(0.5);
    { /* a click on its row names it */
        bn_text q;
        snprintf(x, sizeof x, "%s", tab()->sel_cs);
        CHECK(ctl_naming(tab()) && bn_find(o, 1, 0, &q) && q.r.x < 100.0f);
        bn_click(q.r.x + 3.0f, q.r.y + 5.0f);
        bn_wait(0.5);
        CHECK(sbxc_by_callsign(sbw_box(bn_w), o)->session == tab()->other_ac && strcmp(tab()->sel_cs, x) == 0);
    }
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    CHECK(strstr(desk_last(), ": follow ") != NULL);
    CHECK(rec(cs) != NULL && ctl_error_of(tab(), rec(cs)->session) == NULL && strcmp(rec(cs)->behind, o) == 0);
    look(with("vfr-follows"), cs, SCA_DOWNWIND);
    add("add v s p 28l 6 c172", third);
    say(third, "erd 28l");
    add("add i m j 28r 9 b738", x);
    for (i = 0; i < 24; i++) {
        yes += all_pairs(&miss);
        if (i == 4 && strcmp(rec(cs)->behind, o) == 0)
            say(cs, "ext");
        if (i == 6)
            sim("", "add v s p 16 5 c172");
        if (i == 8)
            sim("", "add i h j 28l 9 b77w");
        sim("", "skip 25");
        bn_wait(0.6);
    }
    CHECK(yes > 10 && miss * 3 < yes);
    if (getenv("SBXUI_SAY") != NULL)
        printf("follow in the air: %d offered, %d more would be taken\n", yes, miss);
    while (sbx_sim_count(desk_sim()) > 0)
        sim(sbx_sim_at(desk_sim(), 0)->callsign, "del");
}

/* ---- commands that are still to come ------------------------------------------------------------------------- */

static int known(const char *cmd, int with_points)
{
    const sbx_cmd *c = sbx_cmd_find(cmd, strlen(cmd));
    if (c != NULL && (!with_points || c->params[0] != '\0'))
        return 1;
    printf("sbxui: panel: `%s%s` is not a command yet: its button is not tested\n", cmd, with_points ? " POINTS" : "");
    return 0;
}

static void to_come(void)
{
    static const struct {
        const char *cmd;
        int points;
    } C[] = {{"return", 0}, {"cl", 0}, {"contact", 0}, {"giveway", 0}, {"hs", 1}};
    char cs[12];
    sca_action a;
    size_t i;
    for (i = 0; i < sizeof C / sizeof *C; i++)
        (void)known(C[i].cmd, C[i].points);
    begin(1);
    if (sbx_cmd_find("return", 6) != NULL) { /* two clicks from anywhere in the air */
        add("add i l j LUMIX 9000 a320", cs);
        say(cs, "fp a320 340 xxdb lumix dct sokra xxna");
        say(cs, "rte lumix dct sokra");
        pick(cs);
        CHECK(offers(cs, "return", &a) && there(&a));
        bn_wait(0.5); /* the panel has only just come */
        CHECK(bn_click_on(a.label));
        bn_wait(1.0);
        CHECK(strstr(desk_last(), ": return") != NULL);
        CHECK(strcmp(rec(cs)->arr, "XXDB") == 0 || (sbxc_fms(sbw_box(bn_w), rec(cs)->session) != NULL &&
                                                    strcmp(sbxc_fms(sbw_box(bn_w), rec(cs)->session)->arr, "XXDB") == 0));
        sim(cs, "del");
    }
    if (sbx_cmd_find("cl", 2) != NULL) {
        add("add i l j 28l 6 a320", cs);
        pick(cs);
        CHECK(offers(cs, "cl 28l", &a) && there(&a));
        say(cs, "cl 28l");
        CHECK(offers(cs, "cl 28l", &a) && !there(&a)); /* it has it */
        sim(cs, "del");
        add("add i l j -90 16 4000 a320", cs); /* the runway that it lands on now, not the one of its approach */
        pick(cs);
        say(cs, "app ils28l");
        CHECK(offers(cs, "cl 28l", &a));
        say(cs, "sidestep 28r");
        CHECK(offers(cs, "cl 28r", &a) && !offers(cs, "cl 28l", &a));
        say(cs, "cl 28r");
        CHECK(sbx_sim_find(desk_sim(), cs)->cleared_land == 1);
        say(cs, "app ils28l");
        say(cs, "circle 16");
        CHECK(offers(cs, "cl 16", &a) && !offers(cs, "cl 28l", &a));
        sim(cs, "del");
    }
    if (sbx_cmd_find("contact", 7) != NULL) {
        add("add i l j 28l 6 a320", cs);
        CHECK(offers(cs, "contact ", &a));
        sim(cs, "del");
    }
    { /* one lets another one go first: a button, and its callsign */
        char o[12];
        const v2_sbx_aircraft *r;
        add("add i l j @s6 a320", cs); /* from the next stand it would be too late to stop */
        add("add i l j @s1 b738", o);
        say(o, "taxi 28l");
        say(cs, "taxi 28l");
        CHECK(until(cs, SCA_TAXIES, 200)); /* off its stand */
        pick(cs);
        CHECK(offers(cs, "giveway ", &a) && there(&a) && offers(cs, "follow ", &a));
        CHECK(!offers(cs, "behind ", &a));
        bn_wait(0.5);
        CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_give_way))));
        bn_type(o);
        bn_key(NK_KEY_ENTER);
        bn_wait(1.0);
        r = rec(cs);
        CHECK(strstr(desk_last(), ": giveway ") != NULL && strstr(desk_last(), o) != NULL);
        CHECK(r != NULL && ctl_error_of(tab(), r->session) == NULL);
        sim(cs, "del");
        CHECK(!offers(o, "giveway ", &a)); /* there is nobody else */
        sim(o, "del");
    }
    end();
}

/* ---- what a person does ------------------------------------------------------------------------------------------ */

static void field(const char *name) /* a click on the number under this name */
{
    bn_text x;
    CHECK(bn_find(name, 1, 0, &x));
    bn_click(x.r.x + 12.0f, x.r.y + 24.0f);
    bn_frames(3);
}

static int sent(const char *cs, const char *line) /* the last that was sent */
{
    char z[200];
    snprintf(z, sizeof z, "%s: %s", cs, line);
    if (strcmp(desk_last(), z) != 0)
        printf("sent \"%s\", not \"%s\"\n", desk_last(), z);
    return strcmp(desk_last(), z) == 0;
}

static void one_breath(void)
{
    char cs[12], z[100];
    bn_text x;
    int n, i;
    begin(1);
    add("add i l j -100 18 5000 a320", cs);
    pick(cs);
    shot("one-breath", 1360);
    /* heading and altitude, then the approach: one instruction */
    field(T(gui_sweatbox_aircraft_heading));
    bn_type("250");
    CHECK(tab()->act->cell == SCA_HDG && strcmp(tab()->hdg, "250") == 0 && tab()->line[0] == '\0');
    bn_key(NK_KEY_TAB);
    bn_frames(2);
    CHECK(tab()->act->cell == SCA_ALT);
    bn_type("3000");
    away();
    shot("filled", 1360);
    n = desk_sent();
    bn_wait(0.5); /* the buttons went down when the first number was typed */
    CHECK(bn_click_on(bn_fill(T(gui_sweatbox_action_cleared_with), bn_fill(T(gui_sweatbox_action_say_ha), "250", bn_fill(T(gui_sweatbox_action_feet), 3000)), "ILS 28R")));
    bn_wait(1.0);
    CHECK(desk_sent() == n + 1 && sent(cs, "ptac 250 3000 i28r"));
    CHECK(tab()->hdg[0] == '\0' && tab()->alt[0] == '\0' && tab()->act->cell == 0);
    /* what it took is there, with its time, and a click writes it down again */
    ctl_time(z, sizeof z, desk_session[0].elapsed_s);
    away();
    for (i = 0; bn_find("ptac 250 3000 i28r", 1, i, &x) && x.r.x < 1060.0f; i++) {} /* it is in the messages, too */
    CHECK(x.r.x > 1060.0f);
    bn_click(x.r.x + 5.0f, x.r.y + 5.0f);
    bn_frames(3);
    CHECK(strcmp(tab()->line, "ptac 250 3000 i28r") == 0);
    ctl_write(tab(), "");
    bn_frames(2);
    /* Enter sends all that is filled as one line; what is said in one breath is told as one */
    field(T(gui_sweatbox_aircraft_altitude));
    bn_type("4000");
    bn_key(NK_KEY_TAB);
    bn_frames(2);
    CHECK(tab()->act->cell == SCA_SPD);
    bn_type("190");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    CHECK(sent(cs, "spd 190") && bn_sees("cm 4000; spd 190"));
    /* the arrow keys and the wheel go in steps; Esc empties, and sends nothing */
    n = desk_sent();
    field(T(gui_sweatbox_aircraft_speed));
    bn_key(NK_KEY_UP);
    bn_frames(2);
    CHECK(strcmp(tab()->spd, "200") == 0);
    bn_key(NK_KEY_DOWN);
    bn_key(NK_KEY_DOWN);
    bn_frames(2);
    CHECK(strcmp(tab()->spd, "180") == 0);
    CHECK(bn_find(T(gui_sweatbox_aircraft_altitude), 1, 0, &x));
    bn_move(x.r.x + 12.0f, x.r.y + 24.0f);
    bn_wheel(1.0f);
    bn_frames(3);
    CHECK(strcmp(tab()->alt, "4500") == 0);
    bn_wheel(1.0f);
    bn_wheel(1.0f);
    bn_frames(3);
    CHECK(strcmp(tab()->alt, "6000") == 0);
    bn_chord(GK_ESC, 0);
    bn_frames(3);
    CHECK(tab()->alt[0] == '\0' && tab()->spd[0] == '\0' && tab()->sel != 0 && desk_sent() == n);
    /* what is typed now is a command again */
    bn_type("fph");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    CHECK(sent(cs, "fph"));
    /* no number: nothing is sent, and the field says so by its frame */
    n = desk_sent();
    field(T(gui_sweatbox_aircraft_heading));
    bn_type("99x");
    bn_key(NK_KEY_ENTER);
    bn_wait(0.6);
    CHECK(desk_sent() == n && strcmp(tab()->hdg, "99x") == 0);
    bn_chord(GK_ESC, 0);
    bn_frames(3);
    /* a turn to the left, by the small buttons */
    field(T(gui_sweatbox_aircraft_heading));
    bn_type("90");
    bn_wait(0.5);
    CHECK(bn_click_on(T(gui_sweatbox_aircraft_left)));
    bn_wait(1.0);
    CHECK(sent(cs, "tl 090"));
    /* the cross takes it back */
    say(cs, "spd 180");
    bn_wait(0.6);
    CHECK(bn_find("180", 1, 0, &x));
    bn_click(x.r.x + 68.0f, x.r.y + 7.0f);
    bn_wait(1.0);
    CHECK(sent(cs, "rns"));
    end();
}

/* The menu: by keyboard alone, by mouse, and at the mouse for another aircraft. */
static void menu(void)
{
    char cs[12], o[12];
    ctl_act *p;
    bn_text x;
    int n;
    begin(1);
    add("add i l j LUMIX 9000 a320", cs);
    add("add i l j 28l 8 a320", o);
    pick(cs);
    p = tab()->act;
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_aircraft_more))));
    bn_frames(3);
    CHECK(p->menu == 1 && bn_says(T(gui_sweatbox_action_group_turn)) && bn_says(T(gui_sweatbox_aircraft_find)));
    away();
    shot("menu", 1360);
    /* typed letters narrow it: by the words, or by the command; they do not go into the command line */
    bn_type("slow");
    CHECK(strcmp(p->find, "slow") == 0 && tab()->line[0] == '\0' && bn_says(T(gui_sweatbox_action_slowest)) && !bn_says(T(gui_sweatbox_action_group_turn)));
    shot("menu-typed", 1360);
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    CHECK(p->menu == 0 && sent(cs, "slowest"));
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_aircraft_more))));
    bn_frames(3);
    bn_type("hfi");
    CHECK(bn_says(bn_ask(T(gui_sweatbox_action_hold_at))));
    bn_key(NK_KEY_BACKSPACE);
    bn_key(NK_KEY_BACKSPACE);
    bn_key(NK_KEY_BACKSPACE);
    bn_frames(2);
    CHECK(p->find[0] == '\0' && p->menu == 1);
    /* down, up, and what asks for more goes into the command line */
    bn_type("hfi");
    n = desk_sent();
    bn_key(NK_KEY_DOWN);
    bn_key(NK_KEY_UP);
    bn_frames(2);
    CHECK(p->row == 0);
    while (p->menu && !bn_like(tab()->tip, "hfix "))
        bn_key(NK_KEY_DOWN);
    bn_key(NK_KEY_ENTER);
    bn_frames(3);
    CHECK(p->menu == 0 && strcmp(tab()->line, "hfix ") == 0 && desk_sent() == n);
    ctl_write(tab(), "");
    bn_frames(2);
    /* nothing is called so, but a group is: all of it. Nothing of that name at all; Esc closes only the menu */
    bn_wait(0.5); /* the button has just come back under the mouse */
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_aircraft_more))));
    bn_type(strchr(T(gui_sweatbox_action_group_pattern), '(') + 1);
    p->find[strlen(p->find) - 1u] = '\0'; /* without the bracket */
    bn_frames(2);
    CHECK(bn_says(T(gui_sweatbox_action_group_pattern)) && !bn_says(T(gui_sweatbox_action_group_radio)));
    for (n = 0; p->find[0] != '\0' && n < 30; n++)
        bn_key(NK_KEY_BACKSPACE);
    n = desk_sent();
    bn_type("qqq");
    CHECK(bn_says(T(gui_sweatbox_aircraft_find_none)));
    bn_key(NK_KEY_ENTER);
    CHECK(p->menu == 1 && desk_sent() == n);
    bn_chord(GK_ESC, 0);
    bn_frames(2);
    CHECK(p->menu == 0 && tab()->sel == rec(cs)->session);
    /* as the list and the map open it, for any aircraft, at the mouse: its buttons are on top; beside it a click only closes it */
    ctl_menu_open(tab(), rec(o)->session, 500.0f, 200.0f);
    bn_frames(3);
    CHECK(tab()->sel == rec(o)->session && p->menu == 1 && p->menu_box.x >= 500.0f && p->menu_box.x < 520.0f);
    CHECK(bn_find(bn_ask(T(gui_sweatbox_action_then_taxi)), 1, 0, &x) && x.r.y < p->menu_box.y + 200.0f);
    shot("menu-at-the-mouse", 1360);
    bn_click(300.0f, 400.0f);
    CHECK(p->menu == 0 && tab()->sel == rec(o)->session && desk_sent() == n);
    /* at the edges it stays in the window */
    ctl_menu_open(tab(), rec(o)->session, 1350.0f, 750.0f);
    bn_frames(3);
    CHECK(p->menu_box.x > 0.0f && p->menu_box.x + p->menu_box.w <= 1360.0f && p->menu_box.y >= 0.0f && p->menu_box.y + p->menu_box.h <= 800.0f);
    bn_chord(GK_ESC, 0);
    bn_frames(2);
    /* by mouse */
    ctl_menu_open(tab(), rec(o)->session, 500.0f, 200.0f);
    bn_frames(3);
    bn_type(T(gui_sweatbox_action_ident));
    CHECK(bn_click_on(T(gui_sweatbox_action_ident)));
    bn_wait(0.6);
    CHECK(p->menu == 0 && sent(o, "id"));
    /* it goes while its menu is open */
    ctl_menu_open(tab(), rec(o)->session, 500.0f, 200.0f);
    bn_frames(3);
    sim(o, "del");
    CHECK(p->menu == 0);
    end();
}

/* ---- the flight plan as a text -------------------------------------------------------------------------- */

static int in_text(void) { return sbw_focused(bn_w) == EDIT_ROUTE; }

/* What stands in the field, its lines as one. */
static const char *text_of(const char *cs)
{
    static sbf_plan p;
    const v2_sbx_aircraft *a = rec(cs);
    int i;
    for (i = 0; a != NULL && i < DRAFTS; i++)
        if (tab()->act->draft[i].ac == a->session)
            return tab()->act->draft[i].now.route;
    if (a == NULL)
        return "";
    sbf_of(a, sbxc_fms(sbw_box(bn_w), a->session), &p);
    return p.route;
}

static void write_all(const char *z)
{
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_frames(2);
    bn_type(z);
    bn_frames(3);
}

static void filed(const char *name) /* `fp`, `vp`: the field says them */
{
    const sbx_cmd *c = sbx_cmd_find(name, strlen(name));
    CHECK(c != NULL && strncmp(strstr(desk_last(), ": ") != NULL ? strstr(desk_last(), ": ") + 2 : "", name, strlen(name)) == 0);
    if (c != NULL)
        pressed[c - sbx_cmd_at(0)] = 1;
}

static void plan_as_text(int width, int height, float at_scale, int tag)
{
    char cs[12], o[12], v[12];
    bn_text x;
    int n0, i;
    scale = at_scale;
    begin(1);
    scale = 1.0f;
    bn_resize(width, height);
    add("add i l j LUMIX 11000 a320", cs);
    add("add i l j KUGAN 9000 b738", o);
    say(cs, "fp a320 110 eidw lumix lumi2r xxdb");
    pick(cs);
    away();
    CHECK(bn_find("EIDW LUMIX LUMI2R XXDB", 1, 0, &x) && !in_text() && !bn_says(T(gui_sweatbox_plan_file)));
    shot("text", tag);
    /* a click, and it can be written in */
    n0 = desk_sent();
    bn_click(x.r.x + 40.0f, x.r.y + 5.0f);
    bn_wait(0.3);
    CHECK(in_text() && bn_says(T(gui_sweatbox_plan_file)) && bn_says(T(gui_sweatbox_plan_cancel)));
    away();
    shot("text-open", tag);
    write_all("lumix kugan banor nowhr xxdk");
    CHECK(strcmp(text_of(cs), "LUMIX KUGAN BANOR NOWHR XXDK") == 0 && desk_sent() == n0);
    CHECK(strcmp(tab()->nav->preview, "fp a320 110 eidw lumix kugan banor nowhr xxdk") == 0);
    CHECK(bn_sees("NOWHR") && bn_sees_like(bn_fill(T(gui_sweatbox_plan_missing), "NOWHR")));
    ctl_fit_all(tab(), 0);
    bn_wait(1.0);
    shot("text-changed", tag);
    /* another aircraft, and what was begun for this one is still there */
    pick(o);
    away();
    CHECK(!in_text() && !bn_says(T(gui_sweatbox_plan_file)) && strstr(text_of(o), "NOWHR") == NULL);
    pick(cs);
    away();
    CHECK(strcmp(text_of(cs), "LUMIX KUGAN BANOR NOWHR XXDK") == 0 && bn_says(T(gui_sweatbox_plan_file)) && desk_sent() == n0);
    /* Enter files it, and the aircraft flies it */
    bn_chord('E', GK_MOD_CMD);
    bn_wait(0.2);
    CHECK(in_text());
    write_all("lumix kugan banor xxdk");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.5);
    CHECK(desk_sent() == n0 + 1);
    filed("fp");
    CHECK(sent(cs, "fp a320 110 eidw lumix kugan banor xxdk") && !in_text() && !bn_says(T(gui_sweatbox_plan_file)));
    CHECK(bn_says("EIDW LUMIX KUGAN BANOR XXDK") && strcmp(rec(cs)->arr, "XXDK") == 0 && bn_sees("BANOR"));
    shot("text-filed", tag);
    /* Enter without a change, and Esc: nothing is sent, and the command line has what it had */
    n0 = desk_sent();
    bn_chord('E', GK_MOD_CMD);
    bn_wait(0.2);
    CHECK(in_text());
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(!in_text() && !ctl_filed_open(tab(), rec(cs)->session) && desk_sent() == n0);
    ctl_write(tab(), "fh 0");
    bn_chord('E', GK_MOD_CMD);
    bn_wait(0.2);
    write_all("xxdb");
    bn_chord(GK_ESC, 0);
    bn_wait(0.3);
    CHECK(!ctl_filed_open(tab(), rec(cs)->session) && strcmp(text_of(cs), "EIDW LUMIX KUGAN BANOR XXDK") == 0 && desk_sent() == n0);
    CHECK(strcmp(tab()->line, "fh 0") == 0 && tab()->sel == rec(cs)->session);
    ctl_write(tab(), "");
    /* a level that is none */
    bn_chord('E', GK_MOD_CMD);
    bn_wait(0.2);
    write_all("lumix xxdb");
    bn_key(NK_KEY_TAB);
    bn_wait(0.2);
    CHECK(sbw_focused(bn_w) == EDIT_LEVEL);
    bn_type("high");
    bn_key(NK_KEY_ENTER);
    bn_wait(0.5);
    CHECK(desk_sent() == n0 && ctl_filed_open(tab(), rec(cs)->session) && bn_sees(T(gui_sweatbox_off_plan_level)));
    shot("text-level", tag);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_type("fl240");
    bn_wait(0.2);
    /* what the server refuses comes back into it, not into the command line */
    desk_refuse("fp", "No, not that one.");
    CHECK(bn_click_on(T(gui_sweatbox_plan_file)));
    bn_wait(1.0);
    CHECK(desk_sent() == n0 + 1 && sent(cs, "fp a320 240 eidw lumix xxdb"));
    CHECK(ctl_filed_open(tab(), rec(cs)->session) && strcmp(text_of(cs), "LUMIX XXDB") == 0 && tab()->line[0] == '\0' && bn_sees("No, not that one."));
    refused++;
    bn_wait(0.5);
    CHECK(bn_click_on(T(gui_sweatbox_plan_file)));
    bn_wait(1.5);
    CHECK(desk_sent() == n0 + 2 && !ctl_filed_open(tab(), rec(cs)->session) && rec(cs)->cruise_ft == 24000 && bn_says("EIDW LUMIX XXDB"));
    /* a long one: three rows of it, all while it is written in; copied as it is */
    say(cs, "fp a320 240 eidw lumix kugan banor velbo tevka lumix kugan banor velbo tevka lumix kugan banor velbo tevka lumix kugan banor velbo xxdk");
    away();
    shot("text-long", tag);
    bn_chord('E', GK_MOD_CMD);
    bn_wait(0.3);
    shot("text-long-open", tag);
    bn_key(NK_KEY_TEXT_SELECT_ALL);
    bn_key(NK_KEY_COPY);
    CHECK(strcmp(bn_clip(), "EIDW LUMIX KUGAN BANOR VELBO TEVKA LUMIX KUGAN BANOR VELBO TEVKA LUMIX KUGAN BANOR VELBO TEVKA LUMIX KUGAN BANOR VELBO XXDK") == 0);
    bn_clip_put("eidw\nlumix\r\nbanor xxdk\n");
    bn_key(NK_KEY_PASTE);
    bn_wait(0.2);
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    CHECK(sent(cs, "fp a320 240 eidw lumix banor xxdk"));
    /* in the air by sight, and one that is parked: they have it too, from the menu and closed as well */
    add("add v s p -190 6 1500 c172", v);
    pick(v);
    away();
    shot("text-vfr", tag);
    tab()->act->folded = 1;
    ctl_menu_open(tab(), rec(v)->session, 300.0f, 100.0f);
    bn_frames(3);
    bn_type(T(gui_sweatbox_action_edit_plan));
    bn_key(NK_KEY_ENTER);
    bn_wait(0.4);
    CHECK(in_text() && !tab()->act->folded && ctl_filed_open(tab(), rec(v)->session));
    write_all("xxdb lumix xxdk");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    filed("vp");
    CHECK(strcmp(rec(v)->arr, "XXDK") == 0 && rec(v)->rules == 'V' && strcmp(rec(v)->route, "LUMIX") == 0);
    add("add i l j @s1 a320", v);
    pick(v);
    away();
    bn_chord('E', GK_MOD_CMD);
    bn_wait(0.3);
    CHECK(in_text());
    write_all("lumix banor xxdk");
    away();
    shot("text-parked", tag);
    bn_key(NK_KEY_TAB);
    bn_wait(0.2);
    bn_type("160");
    bn_key(NK_KEY_ENTER);
    bn_wait(1.0);
    CHECK(sent(v, "fp a320 160 xxdb lumix banor xxdk") && strcmp(rec(v)->arr, "XXDK") == 0);
    /* somebody else has the session: to read only */
    desk_session[0].mine = 0;
    desk_tell();
    bn_wait(0.5);
    for (i = 0; i < 2; i++) {
        CHECK(bn_find("XXDB LUMIX BANOR XXDK", 1, 0, &x));
        bn_click(x.r.x + 10.0f, x.r.y + 5.0f);
        bn_type("x");
        bn_wait(0.3);
        CHECK(!ctl_filed_open(tab(), rec(v)->session) && strcmp(text_of(v), "XXDB LUMIX BANOR XXDK") == 0);
        bn_chord('E', GK_MOD_CMD);
        bn_wait(0.2);
        CHECK(!ctl_filed_open(tab(), rec(v)->session));
    }
    end();
}

/* The flight plan's part: what is behind the aircraft is one line, nothing has a heading that says what its buttons say, and the list of
 * approaches says the numbers that are typed above it. At a size and a scale of the screen; tag: of its pictures. */
static void plan_and_numbers(int width, int height, float at_scale, int tag)
{
    char cs[12], z[120], with_all[160];
    ctl_nav *n;
    const v2_sbx_fms *f;
    bn_text x;
    int k, sent0;
    scale = at_scale;
    begin(1);
    scale = 1.0f;
    bn_resize(width, height);
    n = tab()->nav;
    add("add i l j LUMIX 11000 a320", cs);
    say(cs, "star lumi2r.lumix 28l");
    pick(cs);
    for (k = 0; k < 30 && (f = sbxc_fms(sbw_box(bn_w), tab()->sel)) != NULL && strcmp(rec(cs)->next, "DB503") != 0; k++)
        sim("", "skip 60");
    away();
    CHECK(strcmp(rec(cs)->next, "DB503") == 0);
    CHECK(bn_sees("DB503") && !n->flown_open && !bn_says("DB501"));
    shot("plan-passed", tag);
    for (k = 0; f != NULL && (f->leg[k].flags & V2_SBX_L_DONE); k++) {}
    CHECK(k > 0);
    snprintf(z, sizeof z, TN(gui_sweatbox_plan_flown, (size_t)k), k);
    CHECK(bn_click_on(z));
    away();
    CHECK(n->flown_open && bn_says("DB501"));
    shot("plan-passed-open", tag);
    CHECK(bn_click_on(z));
    away();
    CHECK(!n->flown_open && !bn_says("DB501"));
    /* 250, 3000 and 210, and then the approach from the list: all of it in one breath */
    gw_copy(tab()->hdg, sizeof tab()->hdg, "250");
    gw_copy(tab()->alt, sizeof tab()->alt, "3000");
    gw_copy(tab()->spd, sizeof tab()->spd, "210");
    bn_frames(3);
    CHECK(bn_click_on(T(gui_sweatbox_plan_no_approach)));
    bn_wait(0.5);
    CHECK(n->pick == PICK_APPROACH && bn_click_on(T(gui_sweatbox_plan_clear)));
    bn_wait(0.5);
    for (k = 0; bn_find("ILS 28L", 1, k, &x) && x.r.y < 300.0f; k++) {}
    bn_click(x.r.x + 3.0f, x.r.y + 4.0f);
    away();
    snprintf(z, sizeof z, "%s", bn_fill(T(gui_sweatbox_action_say_has), "250", bn_fill(T(gui_sweatbox_action_feet), 3000), "210"));
    snprintf(with_all, sizeof with_all, "%s", bn_fill(T(gui_sweatbox_action_cleared_with), z, "ILS 28L"));
    shot("approach-with-numbers", tag);
    if (height < 700 && !bn_sees(with_all)) { /* a low window: under the edge of the list */
        bn_move(x.r.x + 3.0f, x.r.y + 4.0f);
        bn_wheel(-4.0f);
        bn_wait(0.5);
    }
    CHECK(bn_sees(with_all));
    sent0 = desk_sent();
    CHECK(bn_click_on(with_all));
    bn_wait(1.0);
    CHECK(desk_sent() == sent0 + 2 && strstr(desk_line(sent0), ": ptac 250 3000 i28l") != NULL && sent(cs, "spd 210"));
    CHECK(tab()->hdg[0] == '\0' && tab()->alt[0] == '\0' && tab()->spd[0] == '\0' && n->pick == PICK_NONE);
    /* what was said and is still to come: a hold; the exit, and the taxi route behind it */
    say(cs, "star lumi2r.lumix 28l");
    say(cs, "hfix db503");
    away();
    CHECK(bn_sees(bn_fill(T(sweatbox_remark_then_hold), "DB503")));
    shot("hold-to-come", tag);
    sim("", "delall");
    add("add i l j 28l 6 a320", cs);
    say(cs, "exit b1");
    say(cs, "taxi @s6");
    pick(cs);
    away();
    CHECK(bn_sees(bn_fill(T(sweatbox_remark_exit_at), "B1")) && bn_sees(bn_fill(T(sweatbox_remark_then_taxi), "@s6")));
    shot("exit-and-taxi", tag);
    end();
}

/* The form for the circuit; what is remembered; the first action for the list. */
static void the_rest(void)
{
    char cs[12];
    sca_action a;
    ctl_act *p;
    begin(1);
    add("add v s p -190 6 1500 c172", cs);
    pick(cs);
    p = tab()->act;
    bn_wait(0.5);
    CHECK(ctl_first(tab(), rec(cs)->session, &a) == 1 && a.line[0] == 'e' && there(&a));
    CHECK(bn_click_on(bn_ask(T(gui_sweatbox_action_enter_pattern))));
    bn_frames(3);
    CHECK(p->form == 1);
    away();
    CHECK(bn_sees(T(gui_sweatbox_aircraft_part_crosswind)) && bn_sees(T(gui_sweatbox_aircraft_part_downwind))); /* in full, in any language */
    CHECK(bn_sees(T(gui_sweatbox_aircraft_part_base)) && bn_sees(T(gui_sweatbox_aircraft_part_final)));
    shot("enter-the-circuit", 1360);
    CHECK(bn_click_on("16"));
    CHECK(bn_click_on(T(gui_sweatbox_aircraft_part_base)));
    CHECK(bn_click_on(T(gui_sweatbox_aircraft_side_right)));
    bn_wait(0.5);
    CHECK(bn_click_on(bn_fill(T(gui_sweatbox_action_join_right_base), "16")));
    bn_wait(1.0);
    CHECK(sent(cs, "erb 16") && p->form == 0);
    sim(cs, "del");
    /* one for which nothing is likelier than the rest */
    add("add i l j LUMIX 9000 a320", cs);
    pick(cs);
    CHECK(ctl_first(tab(), rec(cs)->session, &a) == 0 && ctl_first(tab(), 5u, &a) == 0);
    /* the flight plan is closed by its title, also for the next aircraft and the next day */
    bn_wait(0.5);
    CHECK(bn_click_on(T(gui_sweatbox_plan_title)));
    bn_frames(3);
    CHECK(p->folded == 1 && strcmp(sbw_conf(bn_w, "control.plan"), "closed") == 0);
    shot("plan-closed", 1360);
    CHECK(bn_click_on(T(gui_sweatbox_plan_title)));
    bn_frames(3);
    CHECK(p->folded == 0 && strcmp(sbw_conf(bn_w, "control.plan"), "open") == 0);
    end();
}

/* ---- how much it takes ---------------------------------------------------------------------------------------------- */

static float at_x, at_y, travel;
static int clicks, keys;

static void begin_task(void) /* from the middle of the window, nothing selected */
{
    ctl_write(tab(), "");
    ctl_select(tab(), 0, 0);
    away();
    bn_wait(0.5);
    clicks = keys = 0;
    travel = 0.0f;
    at_x = 680.0f;
    at_y = 400.0f;
}

static void click_at(float x, float y)
{
    travel += hypotf(x - at_x, y - at_y);
    at_x = x;
    at_y = y;
    clicks++;
    bn_move(x, y);
    bn_wait(0.5);
    bn_click(x, y);
    bn_wait(0.5);
}

/* A text in the list at the left (row), or in the panel at the right. */
static void press(const char *z, int row, float dx, float dy)
{
    bn_text x;
    int i, ok = 0;
    for (i = 0; !ok && bn_find(z, 1, i, &x); i++)
        ok = row ? x.r.x < 330.0f : x.r.x > (float)win_w - (win_w > 1100 ? 300.0f : 270.0f);
    if (!ok)
        printf("no \"%s\" to press\n", z);
    CHECK(ok);
    if (ok)
        click_at(x.r.x + (dx > 0.0f ? dx : x.r.w / 2.0f), x.r.y + (dy > 0.0f ? dy : x.r.h / 2.0f));
}
static void row(const char *cs) { press(cs, 1, 0.0f, 0.0f); }
static void button(const char *z) { press(z, 0, 0.0f, 0.0f); }

static void types(const char *z)
{
    keys += (int)strlen(z);
    bn_type(z);
    bn_wait(0.3);
}
static void key(int k)
{
    keys++;
    bn_key(k);
    bn_wait(0.6);
}

/* It took no more than that, and this was sent. */
static void took(const char *task, const char *cs, const char *line, int c, int k)
{
    if (getenv("SBXUI_COUNT") != NULL || clicks > c || keys > k)
        printf("%-36s %d clicks %2d keys %5.0f px  %s\n", task, clicks, keys, (double)travel, desk_last());
    CHECK(clicks <= c && keys <= k);
    if (line != NULL)
        CHECK(sent(cs, line));
}

/* What an instructor does again and again, with the mouse. Most took more before there was one panel. */
static void tasks(void)
{
    char cs[12], o[12], z[100];
    begin(1);
    add("add i l j @s1 a320", cs);
    say(cs, "push");
    CHECK(until(cs, SCA_STANDS, 200));
    say(cs, "taxi 28l");
    CHECK(until(cs, SCA_CROSSES, 600));
    begin_task();
    row(cs);
    button(bn_fill(T(gui_sweatbox_action_cross_runway), "34"));
    took("cross a runway", cs, "cross 34", 2, 0);
    CHECK(until(cs, SCA_READY, 600));
    begin_task();
    row(cs);
    button(T(gui_sweatbox_action_line_up));
    CHECK(sent(cs, "pos"));
    press(T(gui_sweatbox_aircraft_heading_after), 0, 240.0f, 0.0f);
    types("250");
    key(NK_KEY_ENTER);
    took("line up, take off on a heading", cs, "cto 250", 3, 4);
    CHECK(until(cs, SCA_CLIMBS, 300));
    begin_task();
    row(cs);
    bn_wait(0.5);
    CHECK(tab()->sel == rec(cs)->session);
    CHECK(bn_sees("cto 250")); /* it is there */
    took("read what it was told last", cs, NULL, 1, 0);
    begin_task();
    row(cs);
    press(T(gui_sweatbox_aircraft_heading), 0, 12.0f, 24.0f);
    types("300");
    key(NK_KEY_TAB);
    types("7000");
    key(NK_KEY_TAB);
    types("210");
    key(NK_KEY_ENTER);
    took("turn, climb and slow down", cs, "spd 210", 2, 13);
    if (sbx_cmd_find("return", 6) != NULL) { /* the one that the owner of a session asked for */
        begin_task();
        row(cs);
        button(bn_fill(T(gui_sweatbox_action_return_to), "XXDB"));
        took("bring a departure back", cs, "return", 2, 0);
    }
    sim(cs, "del");

    add("add i l j LUMIX 11000 a320", cs);
    say(cs, "star lumi2r.lumix 28l");
    begin_task();
    row(cs);
    button(bn_fill(T(gui_sweatbox_action_descend_via), "LUMI2R"));
    took("descend via the arrival", cs, "dvia", 2, 0);
    begin_task();
    row(cs);
    button(bn_fill(T(gui_sweatbox_action_hold_fix), "DB501"));
    took("hold at the next fix", cs, "hfix db501", 2, 0);
    say(cs, "xhold");
    say(cs, "spd 210");
    begin_task();
    row(cs);
    press("210", 0, 68.0f, 7.0f);
    took("take a speed back", cs, "rns", 2, 0);
    sim(cs, "del");

    add("add i l j -100 18 5000 a320", cs); /* vectors to the approach, in one breath: of 28L, as the one before was told */
    begin_task();
    row(cs);
    press(T(gui_sweatbox_aircraft_heading), 0, 12.0f, 24.0f);
    types("250");
    key(NK_KEY_TAB);
    types("3000");
    snprintf(z, sizeof z, "%s", bn_fill(T(gui_sweatbox_action_say_ha), "250", bn_fill(T(gui_sweatbox_action_feet), 3000)));
    button(bn_fill(T(gui_sweatbox_action_cleared_with), z, "ILS 28L"));
    took("vectors to an approach", cs, "ptac 250 3000 i28l", 3, 8);
    sim(cs, "del");

    add("add i l j 28l 6 a320", cs); /* what comes after the landing, said before it */
    begin_task();
    row(cs);
    button(bn_ask(T(gui_sweatbox_action_exit_at)));
    types("b1");
    key(NK_KEY_ENTER);
    button(bn_ask(T(gui_sweatbox_action_then_taxi)));
    types("@s6");
    key(NK_KEY_ENTER);
    took("land, exit, taxi to a stand", cs, "taxi @s6", 3, 7);
    add("add i l j 28r 8 b738", o); /* and one behind it, by sight */
    begin_task();
    row(o);
    button(bn_ask(T(gui_sweatbox_aircraft_more)));
    types("behind");
    key(NK_KEY_ENTER);
    types(cs);
    key(NK_KEY_ENTER);
    snprintf(z, sizeof z, "visual 28r behind %s", cs);
    took("by sight behind another", o, z, 2, 15);
    sim(o, "del");
    sim(cs, "del");
    add("add v s p 28l 4 c172", cs);
    say(cs, "mlt");
    begin_task();
    row(cs);
    button(T(gui_sweatbox_action_go_around));
    CHECK(sent(cs, "ga"));
    CHECK(until(cs, SCA_V_CLIMBS, 60));
    bn_wait(0.5);
    button(T(gui_sweatbox_action_turn_crosswind));
    took("go around, then the circuit", cs, "tc", 3, 0);
    sim(cs, "del");
    add("add i l j 28l 4 a320", cs); /* an airliner without a plan */
    begin_task();
    row(cs);
    button(T(gui_sweatbox_action_go_around));
    CHECK(until(cs, SCA_MISSED, 60));
    bn_wait(0.5);
    button(T(gui_sweatbox_action_right_traffic));
    took("go around, then the circuit, an airliner", cs, "rwy 28l right", 3, 0);
    CHECK(rec(cs)->traffic > 0);
    end();
}

/* The card of the circuit: what holds is lit and a press on it sends nothing; anything else is one press, and is lit once it is so. */
static void around(void)
{
    static const int SIZE[][2] = {{1360, 800}, {1024, 640}};
    char cs[12], z[60];
    int i, n;
    for (i = 0; i < 2; i++) {
        win_w = SIZE[i][0];
        win_h = SIZE[i][1];
        begin(1);
        add("add v s p 28l 4 c172", cs);
        say(cs, "erd 28l");
        CHECK(until(cs, SCA_DOWNWIND, 400));
        pick(cs);
        bn_wait(0.5);
        CHECK(rec(cs)->traffic > 0 && rec(cs)->circuit_nm10 > 0 && bn_cut_text() == 0);
        n = desk_sent();
        CHECK(bn_click_on(T(gui_sweatbox_action_right_traffic)) && bn_click_on(T(gui_sweatbox_action_normal_approach)));
        bn_wait(0.5);
        CHECK(desk_sent() == n);
        button(T(gui_sweatbox_action_short_approach));
        CHECK(sent(cs, "msa") && (rec(cs)->circuit & V2_SBX_CIRCUIT_SHORT));
        button(T(gui_sweatbox_action_normal_approach));
        CHECK(sent(cs, "mna") && !(rec(cs)->circuit & V2_SBX_CIRCUIT_SHORT));
        text_snprintf(z, sizeof z, T(gui_sweatbox_action_circuit_miles), 1.5);
        if (i == 0) { /* there is room for it */
            button(z);
            CHECK(sent(cs, "ps 1.5") && rec(cs)->circuit_nm10 == 15);
            CHECK(bn_says(T(gui_sweatbox_action_circuit)));
        } else
            CHECK(!bn_says(z));
        button(T(gui_sweatbox_action_left_traffic));
        CHECK(sent(cs, "rwy 28l left") && rec(cs)->traffic < 0 && strcmp(rec(cs)->runway, "28L") == 0);
        button("28R");
        CHECK(sent(cs, "rwy 28r") && strcmp(rec(cs)->runway, "28R") == 0);
        CHECK(until(cs, SCA_V_FINAL, 900)); /* and there it comes in */
        CHECK(strcmp(rec(cs)->runway, "28R") == 0);
        end();
    }
    win_w = 1360;
    win_h = 800;
}

/* Everything there is was seen, and every command was tried. */
static void all_seen(void)
{
    size_t i;
    for (i = SCA_NONE + 1; i < SCA_STATES; i++)
        if (!seen[0][i] && !seen[1][i])
            printf("no aircraft was in situation %u\n", (unsigned)i);
        else
            CHECK(1);
    for (i = SCA_NONE + 1; i < SCA_STATES; i++)
        CHECK(seen[0][i] || seen[1][i]);
    for (i = 0; i < sbx_cmd_count(); i++) {
        const sbx_cmd *c = sbx_cmd_at(i);
        if (!(c->flags & SBX_C_AIRCRAFT) || (c->flags & SBX_C_DESK) || c->group == SBX_G_DEBUG)
            continue;
        if (!pressed[i])
            printf("`%s` was offered nowhere\n", c->name);
        CHECK(pressed[i]);
    }
}

void panel_of_one(const char *dir)
{
    const char *seed = getenv("SBXUI_SEED"), *steps = getenv("SBXUI_STEPS");
    int data;
    shots = dir;
    CHECK(nav_world_apt(&apt) == 0);
    buf_init(&saved, 32u << 20);
    if (seed != NULL) { /* only that, as often as wanted */
        for (data = 0; data < 2; data++)
            by_chance(data, (uint32_t)atoi(seed), steps != NULL ? atoi(steps) : 60);
        for (data = 0; data < 2; data++)
            by_anybody(data, (uint32_t)atoi(seed), steps != NULL ? atoi(steps) : 400);
        buf_free(&saved);
        sbx_apt_free(&apt);
        return;
    }
    if (getenv("SBXUI_CASE") != NULL && strcmp(getenv("SBXUI_CASE"), "text") == 0) { /* only the flight plan as a text */
        plan_as_text(1360, 800, 1.0f, 1360);
        plan_as_text(1024, 640, 1.0f, 1024);
        plan_as_text(1024, 640, 1.5f, 150);
        buf_free(&saved);
        sbx_apt_free(&apt);
        return;
    }
    for (data = 0; data < 2; data++) {
        begin(data);
        departure();
        landing();
        vectors();
        by_sight();
        number_two();
        helicopter();
        if (data)
            plans();
        end();
    }
    plan_as_text(1360, 800, 1.0f, 1360);
    plan_as_text(1024, 640, 1.0f, 1024);
    plan_as_text(1024, 640, 1.5f, 150);
    all_seen();
    for (data = 0; data < 2; data++) { /* these found the most when there was something to find; SBXUI_SEED=N for others */
        by_chance(data, 17, 30);
        by_chance(data, 27, 30);
        by_chance(data, 62, 40);
        by_anybody(data, 1, 150);
        by_anybody(data, 2, 150);
    }
    one_breath();
    menu();
    plan_and_numbers(1360, 800, 1.0f, 1360);
    plan_and_numbers(1024, 640, 1.0f, 1024);
    plan_and_numbers(1024, 640, 1.5f, 150);
    the_rest();
    tasks();
    around();
    to_come();
    buf_free(&saved);
    sbx_apt_free(&apt);
}
