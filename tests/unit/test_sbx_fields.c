/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A sweatbox with several airports (sweatbox/field.c, prefix.c), between two that are invented: XXDB of nav_world.h, and XXDC 60 miles
 * to the south-east, which has the same runways, stands and procedures by the same names. */
#include <math.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_worlds.h"
#include "suites.h"
#include "sweatbox/native.h"

/* ---- two airports side by side are two sessions ------------------------------------------------------------- */

#define NEAR 29.0 /* miles: farther away it may belong to the other one, and that one's wind blows */

/* All that people see of it, but for the numbers of its ways and plans, which are the session's. */
static sbx_ac seen_of(const sbx_sim *s, uint32_t id)
{
    sbx_ac a = *play_at(s, id);
    a.way = a.way != 0;
    a.then = a.then != 0;
    a.fms = a.fms != 0;
    return a;
}

static const char *differs(const sbx_ac *a, const sbx_ac *b)
{
    static char text[900];
    snprintf(text, sizeof text, "%s %s %.9f %.9f %.6f ft %.6f kt %.6f | %s | %s <> %s %.9f %.9f %.6f ft %.6f kt %.6f | %s | %s", a->callsign, a->at, a->pos.lat, a->pos.lon, a->alt_ft,
             a->gs_kt, a->hdg, a->status, a->todo, b->at, b->pos.lat, b->pos.lon, b->alt_ft, b->gs_kt, b->hdg, b->status, b->todo);
    return text;
}

static int same_there(const sbx_sim *one, const sbx_sim *both, uint32_t id, const char *after)
{
    sbx_ac a = seen_of(one, id), b = seen_of(both, id);
    t_checks++;
    if (memcmp(&a, &b, sizeof a) == 0)
        return 1;
    t_fail(__FILE__, __LINE__, "%u after \"%s\": %s", (unsigned)id, after, differs(&a, &b));
    return 0;
}

/* What else can be asked about it: its ways, its plan, the wind around it. */
typedef struct {
    sbx_way way, then;
    sbx_fms fms;
    sbx_along along;
    int off;
    char fix[12];
    char wind[100];
} views;

static void views_of(sbx_sim *s, uint32_t id, views *v)
{
    const sbx_ac *a = play_at(s, id);
    sbx_pt o = sim_field_of(s, (unsigned)sim_slot(s, a->at))->g.pl.o;
    size_t i;
    memset(v, 0, sizeof *v);
    (void)sbx_sim_way(s, id, &v->way);
    (void)sbx_sim_then(s, id, &v->then);
    (void)sbx_sim_fms(s, id, &v->fms);
    (void)sbx_sim_along(s, id, &v->along);
    v->off = sbx_sim_off_route(s, id, v->fix);
    (void)sbx_sim_wind_words(s, a->pos, a->alt_ft, v->wind, sizeof v->wind);
    v->way.no = v->then.no = v->fms.no = 0;
    for (i = 0; i < v->fms.npt && sbx_dist_nm(v->fms.pt[i], o) < NEAR; i++)
        ;
    memset(&v->fms.pt[i], 0, (SBX_FMS_POINTS - i) * sizeof v->fms.pt[0]);
    v->fms.npt = i;
}

static void same_views(sbx_sim *one, sbx_sim *both, uint32_t id)
{
    static views a, b;
    views_of(one, id, &a);
    views_of(both, id, &b);
    t_checks++;
    if (memcmp(&a, &b, sizeof a) != 0)
        t_fail(__FILE__, __LINE__, "%u: another%s%s%s%s%s%s", (unsigned)id, memcmp(&a.way, &b.way, sizeof a.way) ? " way" : "", memcmp(&a.then, &b.then, sizeof a.then) ? " next way" : "",
               memcmp(&a.fms, &b.fms, sizeof a.fms) ? " plan" : "", memcmp(&a.along, &b.along, sizeof a.along) ? " line" : "", a.off != b.off || strcmp(a.fix, b.fix) != 0 ? " place on it" : "",
               strcmp(a.wind, b.wind) != 0 ? " wind" : "");
}

/* What is not a command for one aircraft: a flight plan amended, or taken over, other navigation data (the same again), back in time. */
static void done_to(sbx_sim *s, uint32_t id, unsigned what)
{
    static sbx_fms f;
    const sbx_ac *a = id != 0 ? play_at(s, id) : NULL;
    sbx_fms_now now;
    if (what == 0)
        T_EQ_INT(sbx_sim_amend(s, id, "B738", a->at, "XXDZ", 24000, 'I', "LUMI1A LUMIX", ""), 0);
    else if (what == 1)
        sbx_sim_set_nav(s, sbx_sim_nav(s), "twin");
    else if (what == 2) {
        T_EQ_INT(play_cmd(s, 0, "back 10"), 0);
        T_EQ_INT(play_cmd(s, 0, "un"), 0);
    } else if (a->lnav != 0 && sbx_sim_fms(s, id, &f)) {
        memset(&now, 0, sizeof now);
        now.lnav = a->lnav;
        now.vnav = a->vnav;
        now.app_cleared = a->app_cleared;
        now.missed = a->missed;
        now.want_hdg = a->want_hdg;
        now.want_alt = a->want_alt;
        T_EQ_INT(sbx_sim_take_fms(s, id, &f, &now), 0);
    }
}

static unsigned n_done, n_told;

/* Where there are several airports, a line that the simulation writes itself has the airport in front of its runway. */
static char *without_airport(char *text)
{
    char *p = text;
    while ((p = strstr(p, "XXD")) != NULL)
        if (p[3] != '\0' && p[4] == '/')
            memmove(p, p + 5, strlen(p + 5) + 1u);
        else
            p++;
    return text;
}

/* The same command: the same answer. */
static void tell_both(sbx_sim *one, sbx_sim *both, uint32_t id, const char *line)
{
    char said[sizeof play_answer];
    int rc = play_cmd(one, id, line), rc2;
    memcpy(said, play_answer, sizeof said);
    rc2 = play_cmd(both, id, line);
    n_told++;
    n_done += rc == 0;
    t_checks++;
    if (rc != rc2 || strcmp(said, without_airport(play_answer)) != 0)
        t_fail(__FILE__, __LINE__, "%u \"%s\": %d %s <> %d %s", (unsigned)id, line, rc, said, rc2, play_answer);
}

static void twins(uint32_t seed, double secs, int third)
{
    sbx_sim *x = worlds_one(1, 0), *y = worlds_one(1, 0), *both = third ? worlds_three(1) : worlds_one(1, 1);
    sbx_apt a;
    uint32_t v = seed, i, n, all;
    size_t heard;
    char err[200] = "";
    T_CASE("two airports side by side are two sessions");
    worlds_fill(x, seed);
    n = (uint32_t)sbx_sim_count(x);
    /* the same ids: they say in which step it is looked at */
    worlds_fill(y, seed);
    play_cmd(y, 0, "delall");
    T_EQ_INT(nav_world_twin_apt(&a), 0);
    T_EQ_INT(sbx_sim_set_airport(y, &a, err, sizeof err), 0);
    sbx_apt_free(&a);
    worlds_fill(y, seed + 7u);
    worlds_fill(both, seed);
    sbx_sim_here(both, NAV_TWIN);
    worlds_fill(both, seed + 7u);
    all = (uint32_t)sbx_sim_count(both);
    T_EQ_INT(all, sbx_sim_count(y) + n);
    if (seed % 2u == 0) { /* each has its own wind */
        T_EQ_INT(play_cmd(x, 0, "wind xxdb 240/15g25"), 0);
        T_EQ_INT(play_cmd(y, 0, "wind xxdc 100/20"), 0);
        T_EQ_INT(play_cmd(both, 0, "wind xxdb 240/15g25"), 0);
        T_EQ_INT(play_cmd(both, 0, "wind xxdc 100/20"), 0);
    }
    for (i = 0; i < (uint32_t)(secs * 5.0); i++) {
        uint32_t id = 1u + worlds_dice(&v, all), k;
        const char *line = worlds_told(&v);
        int same = 1;
        if (worlds_dice(&v, 5) == 0) { /* about another one there */
            uint32_t other = id <= n ? 1u + worlds_dice(&v, n) : n + 1u + worlds_dice(&v, all - n);
            line = worlds_about(&v, play_at(both, other)->callsign);
        }
        if (i % 3u == 0)
            tell_both(id <= n ? x : y, both, id, line);
        if (i % 50u == 1u && i > 50u && worlds_dice(&v, 4) == 0) {
            unsigned what = worlds_dice(&v, 4);
            done_to(id <= n ? x : y, id, what);
            done_to(both, id, what);
            if (what == 1 || what == 2)
                done_to(id <= n ? y : x, 0, what);
        }
        play_heard[0] = '\0';
        sbx_sim_step(x);
        sbx_sim_step(y);
        heard = strlen(without_airport(play_heard));
        play_heard[0] = '\0';
        sbx_sim_step(both);
        T_EQ_INT(strlen(without_airport(play_heard)), heard); /* what is reported may have another order */
        for (k = 1; k <= all && same; k++) {
            const sbx_sim *one = k <= n ? x : y;
            const sbx_ac *c = sbx_sim_get(one, k);
            same = (c == NULL || sbx_dist_nm(c->pos, one->slot[0].f->g.pl.o) < NEAR) && same_there(one, both, k, line);
        }
        for (k = 1; k <= all && same && i % 50u == 0; k++)
            if (sbx_sim_get(both, k) != NULL)
                same_views(k <= n ? x : y, both, k);
        if (!same)
            break;
    }
    sbx_sim_free(x);
    sbx_sim_free(y);
    sbx_sim_free(both);
}

/* ---- the airport in front of a place ------------------------------------------------------------------------ */

static const struct {
    const char *plain, *named;
} with[] = {
    {"taxi 28L cross 16", "taxi xxdc/28L cross xxdc/16"}, {"taxi B B2 28L hs 16", "taxi B B2 xxdc/28L hs xxdc/16"}, {"taxi 28R", "taxi xxdc 28R"},
    {"taxi @S5", "taxi xxdc/@S5"}, {"taxi @S3", "taxi @xxdc/S3"}, {"taxi @S2", "taxi xxdc @S2"}, {"push D", "push xxdc/D"}, {"hold 16", "hold xxdc/16"},
    {"cross 16", "cross xxdc/16"}, {"hs 16", "hs xxdc/16"}, {"lahso 16", "lahso xxdc/16"}, {"exit A1", "exit xxdc/A1"},
    {"exit B1", "exit xxdc/B1"}, {"cl 28L", "cl xxdc/28L"}, {"cl 28R", "cl xxdc 28R"}, {"elc 28R", "elc xxdc/28R"}, {"eld 28L", "eld xxdc/28L"}, {"elb 28L", "elb xxdc/28L"},
    {"erc 28R", "erc xxdc/28R"}, {"erd 28L", "erd xxdc/28L"}, {"erb 28R", "erb xxdc 28R"}, {"ef 28L", "ef xxdc/28L"}, {"ef 16", "ef XXDC/16"}, {"app ils28l", "app xxdc/ils28l"},
    {"app r28lz", "app xxdc r28lz"}, {"app ils 28r", "app xxdc ils 28r"}, {"app i16", "app xxdc/i16"}, {"expect ils28l", "expect xxdc/ils28l"}, {"visual 28R", "visual xxdc/28R"},
    {"visual 28L", "visual xxdc/28L"}, {"ptac 250 3000 ils28l", "ptac 250 3000 xxdc/ils28l"}, {"loc 28L", "loc xxdc/28L"}, {"circle 16", "circle xxdc/16"},
    {"sidestep 28L", "sidestep xxdc/28L"}, {"return 28L", "return xxdc/28L"}, {"return", "return xxdc"}, {"return ils28r", "return xxdc/ils28r"}, {"rwy 28L", "rwy xxdc/28L"},
    {"land @S5", "land xxdc/@S5"}, {"dct 28L", "dct xxdc/28L"}, {"in 9 taxi @S1", "in 9 taxi xxdc/@S1"}, {"at 3000 visual 28L", "at 3000 visual xxdc/28L"},
    {"cm 3000", "cm 3000"}, {"fh 100", "fh 100"}, {"cto", "cto"}, {"ctomlt", "ctomlt"}, {"spd 160", "spd 160"}, {"push", "push"}, {"missed", "missed"}, {"cl", "cl"},
};
#define WITH (sizeof with / sizeof *with)

static const struct {
    const char *plain, *named;
} alone[] = {
    {"add i l j 28L 14", "add i l j xxdc/28L 14"}, {"add i l j 28R 18", "add i l j xxdc 28R 18"}, {"add i l j @S1", "add i l j @xxdc/S1"}, {"add v s p -120 7 2000", "add v s p xxdc/-120 7 2000"},
    {"departures 1", "departures xxdc 1"}, {"arrivals 28r 2 5", "arrivals xxdc/28r 2 5"}, {"ops", "ops xxdc"}, {"procs", "procs xxdc"}, {"procs 28L", "procs xxdc/28L"},
    {"chart ils28l", "chart xxdc/ils28l"}, {"topalt lumi 7000", "topalt xxdc/lumi 7000"}, {"topalt", "topalt xxdc"},
    {"active 28L", "active xxdc/28L"}, {"active 28R", "active xxdc 28R"}, {"active auto", "active xxdc auto"}, {"active", "active xxdc"},
};
#define ALONE (sizeof alone / sizeof *alone)

/* The commands that take no airport in front of anything. */
static const struct {
    const char *names, *why;
} without[] = {
    {"res nostop pass tspd pos cto ctomlt ctomrt ctopp ctoc fh fph cm spd orbit tld trd level exp rate pd block mach rns slowest fastest fas hhere efc where atx capp "
     "missed mlt mrt fs tg sg la go ga ext tc td tb msa mna ps ml3 mr3 m2 no270 mls mrs el er sq sqi id sn ss contact say remarks rename p un del delall back skip spacing "
     "taxispeed autodel reports seed fhn sln getcoords moveto appmode setairline",
     "they name no place"},
    {"tl tr int radial offset arc depart skipfix rejoin cfix xalt xspd hfix xhold fix cvia dvia report", "a fix, which is the same for all airports"},
    {"rte then via asfiled fp vp sid star", "a route: what has a slash in it is a runway or a limit, and procedures are of the airports of the flight plan"},
    {"clr", "a clearance is of the airport that the aircraft leaves, and what follows \"to\" is where it goes"},
    {"giveway follow", "an aircraft"},
    {"in at", "the command behind it has it"},
    {"wind", "its first word is an airport already"},
};

static int listed(const char *names, const char *name)
{
    size_t n = strlen(name);
    const char *p;
    for (p = strstr(names, name); p != NULL; p = strstr(p + 1, name))
        if ((p == names || p[-1] == ' ') && (p[n] == ' ' || p[n] == '\0'))
            return 1;
    return 0;
}

static void table(void)
{
    size_t i, k, n;
    T_CASE("each command names places of any airport, or none");
    for (i = 0; i < sbx_cmd_count(); i++) {
        const sbx_cmd *c = sbx_cmd_at(i);
        int tried = 0;
        if (c->flags & SBX_C_DESK) { /* not for the simulation */
            T_ASSERT(!(c->flags & SBX_C_PLACES));
            continue;
        }
        for (k = n = 0; k < sizeof without / sizeof *without; k++)
            n += listed(without[k].names, c->name) ? 1u : 0u;
        t_checks++;
        if (n != ((c->flags & SBX_C_PLACES) ? 0u : 1u))
            t_fail(__FILE__, __LINE__, "%s: with an airport or without?", c->name);
        for (k = 0; k < WITH; k++)
            tried |= sbx_cmd_find(with[k].named, strcspn(with[k].named, " ")) == c && strcmp(with[k].plain, with[k].named) != 0;
        for (k = 0; k < ALONE; k++)
            tried |= sbx_cmd_find(alone[k].named, strcspn(alone[k].named, " ")) == c;
        t_checks++;
        if ((c->flags & SBX_C_PLACES) && !tried)
            t_fail(__FILE__, __LINE__, "%s was not tried with an airport", c->name);
    }
}

static unsigned char named_done[WITH];

#define OK_ID(sim, id, line) T_EQ_INT(play_cmd((sim), (id), (line)), 0)
#define OK_AT(sim, line) OK_ID(sim, 0, line)

/* Those that are for no aircraft. */
static void for_none(void)
{
    sbx_sim *plain = worlds_one(1, 1), *named = worlds_one(1, 1);
    uint32_t i, k;
    T_CASE("an airport in front of a place, for no aircraft");
    sbx_sim_here(plain, NAV_TWIN);
    OK_AT(plain, "add i l j 28L 3");
    OK_AT(named, "add i l j xxdc/28L 3");
    OK_ID(plain, 1, "cl");
    OK_ID(named, 1, "cl");
    play_run(plain, 200); /* `ops` has something to say */
    sbx_check_init(&play_check);
    play_run(named, 200);
    for (i = 0; i < ALONE; i++) {
        char said[sizeof play_answer];
        t_checks++;
        if (play_cmd(plain, 0, alone[i].plain) != 0)
            t_fail(__FILE__, __LINE__, "\"%s\": %s", alone[i].plain, play_said);
        memcpy(said, play_answer, sizeof said);
        t_checks++;
        if (play_cmd(named, 0, alone[i].named) != 0 || strcmp(said, play_answer) != 0)
            t_fail(__FILE__, __LINE__, "\"%s\": %s <> %s", alone[i].named, said, play_answer);
        T_EQ_INT(sbx_sim_count(plain), sbx_sim_count(named));
        for (k = 1; k <= sbx_sim_count(plain); k++) {
            T_EQ_STR(play_at(named, k)->at, NAV_TWIN);
            same_there(plain, named, k, alone[i].named);
        }
    }
    sbx_sim_free(plain);
    sbx_sim_free(named);
}

static void prefixes(uint32_t seed, double secs)
{
    sbx_sim *plain = worlds_one(1, 1), *named = worlds_one(1, 1);
    uint32_t v = seed, i, k, n;
    T_CASE("an airport in front of a place");
    sbx_sim_here(plain, NAV_TWIN);
    worlds_fill(plain, seed);
    sbx_sim_here(named, NAV_TWIN);
    worlds_fill(named, seed);
    n = (uint32_t)sbx_sim_count(plain);
    T_EQ_INT(sbx_sim_count(named), n);
    for (i = 0; i < (uint32_t)(secs * 5.0); i++) {
        uint32_t id = 1u + worlds_dice(&v, n), w = worlds_dice(&v, WITH);
        int same = 1;
        if (i % 3u == 0) {
            char said[sizeof play_answer];
            int rc = play_cmd(plain, id, with[w].plain);
            memcpy(said, play_answer, sizeof said);
            t_checks++;
            named_done[w] |= rc == 0;
            if (play_cmd(named, id, with[w].named) != rc || (strcmp(said, play_answer) != 0 && strncmp(with[w].plain, "at ", 3) != 0)) /* it says the line again */
                t_fail(__FILE__, __LINE__, "%u \"%s\": %d %s <> %s", (unsigned)id, with[w].named, rc, said, play_answer);
        }
        sbx_sim_step(plain);
        sbx_sim_step(named);
        for (k = 1; k <= n && same; k++) {
            const sbx_ac *c = sbx_sim_get(plain, k);
            same = (c == NULL || sbx_dist_nm(c->pos, plain->slot[1].f->g.pl.o) < NEAR) && same_there(plain, named, k, with[w].named);
        }
        if (!same)
            break;
    }
    sbx_sim_free(plain);
    sbx_sim_free(named);
}

/* ---- one that belongs to another airport ------------------------------------------------------------------ */

/* In the air at XXDB, on its way to XXDC, 25 miles from each. */
static uint32_t between(sbx_sim *s)
{
    uint32_t id = play_add(s, "i l j -123 25 5000 a320");
    OK(id, "fh 120");
    play_run(s, 1);
    T_EQ_STR(play_at(s, id)->at, "XXDB");
    return id;
}

/* With that airport in front it belongs there from now on, and is where it was. */
static void goes_there(void)
{
    static const char *const line[] = {"app xxdc/ils28l",  "app xxdc ils 28r", "ptac 100 3000 xxdc/ils10l", "loc xxdc/10L", "visual xxdc/28L", "return xxdc/28L", "return xxdc", "return xxdc/ils28l",
                                       "elc xxdc/28R",     "eld xxdc/28L",     "elb xxdc/28L",              "erc xxdc/28R", "erd xxdc/28L",    "erb xxdc/28R",    "ef xxdc/28L", "dct xxdc/28L", "expect xxdc/ils28l"};
    static const char *const does[] = {"fh 100", "erd 28L", "orbit l", "app ils28l", "dct lumix"};
    size_t i, k;
    T_CASE("a command that names another airport");
    for (i = 0; i < sizeof line / sizeof *line; i++)
        for (k = 0; k < sizeof does / sizeof *does; k++) {
            sbx_sim *s = worlds_one(5, 1);
            uint32_t id = between(s);
            sbx_ac was;
            OK(id, does[k]);
            play_run(s, 3);
            was = *play_at(s, id);
            if (k > 0 && k < 4 && strncmp(line[i], "expect", 6) == 0) { /* that alone sends it nowhere */
                if (k == 3)
                    OK(id, line[i]);
                else {
                    NO(id, line[i], play_text(TE(sweatbox_refused_busy_at_airport), "XXDB", "XXDC"));
                    T_EQ_STR(play_at(s, id)->at, "XXDB");
                    T_EQ_STR(play_at(s, id)->status, was.status);
                }
                sbx_sim_free(s);
                continue;
            }
            OK(id, line[i]);
            T_EQ_STR(play_at(s, id)->at, "XXDC");
            T_ASSERT(sbx_dist_ft(play_at(s, id)->pos, was.pos) < 0.01);
            T_ASSERT(play_at(s, id)->alt_ft == was.alt_ft && play_at(s, id)->hdg == was.hdg);
            play_run(s, 30);
            t_checks++;
            if (strcmp(play_at(s, id)->at, "XXDC") != 0)
                t_fail(__FILE__, __LINE__, "\"%s\", \"%s\": %s, %s", does[k], line[i], play_at(s, id)->at, play_at(s, id)->status);
            sbx_sim_free(s);
        }
}

/* Cleared for an approach of an airport, it is that airport's, however far it is and whatever is nearer. */
static void cleared_there(void)
{
    static const char *const line[] = {"app xxdc/ils28l", "app", "return xxdc/ils28l", "visual xxdc/28L"};
    size_t i;
    T_CASE("cleared for an approach of the farther airport");
    for (i = 0; i < sizeof line / sizeof *line; i++) {
        sbx_sim *s = worlds_one(5, 1);
        uint32_t id = play_add(s, "i l j -123 15 5000 a320");
        OK(id, "fp a320 140 xxdb ostim xxdc");
        OK(id, "fh 120");
        NO(id, i % 2u == 0 ? "app ils99" : "app ils28l from nowhere", ""); /* refused: as it was */
        T_EQ_STR(play_at(s, id)->at, "XXDB");
        if (i == 1) {
            OK(id, "expect xxdc/ils28l");
            play_run(s, 6);
            T_EQ_STR(play_at(s, id)->at, "XXDB"); /* that is no clearance, and it flies a heading */
            NO(id, "sidestep 16", ""); /* it is not beside the other one */
            T_EQ_STR(play_at(s, id)->at, "XXDB");
        }
        OK(id, line[i]);
        T_EQ_STR(play_at(s, id)->at, "XXDC");
        play_run(s, 12);
        t_checks++;
        if (strcmp(play_at(s, id)->at, "XXDC") != 0)
            t_fail(__FILE__, __LINE__, "\"%s\": %s, %s", line[i], play_at(s, id)->at, play_at(s, id)->status);
        sbx_sim_free(s);
    }
}

/* What it cannot be told, and stays as it is. */
static void stays_there(void)
{
    static const char *const ground[] = {"taxi xxdc/28L", "taxi @xxdc/S1", "taxi xxdc 28L", "push xxdc/D", "return xxdc", "rwy xxdc/28L", "taxi B xxdc/28L", "app xxdc/ils28l"};
    sbx_sim *s = worlds_one(6, 1);
    uint32_t id = play_add(s, "i l j @S1 a320"), up;
    char icao[8];
    size_t i;
    T_CASE("a command that names another airport is refused");
    for (i = 0; i < sizeof ground / sizeof *ground; i++) {
        NO(id, ground[i], play_text(TE(sweatbox_refused_is_at_airport), "XXDB"));
        T_EQ_STR(play_at(s, id)->at, "XXDB");
        T_EQ_INT(play_at(s, id)->st, SBX_ST_PARKED);
    }
    /* one that is not here */
    NO(id, "taxi xxdk/27", play_text(TE(sweatbox_refused_airport_not_here), "XXDK"));
    NO(0, "add i l j xxdk/27 10", play_text(TE(sweatbox_refused_airport_not_here), "XXDK"));
    NO(id, "in 20 taxi xxdk/27", play_text(TE(sweatbox_refused_airport_not_here), "XXDK"));
    T_EQ_INT(sbx_sim_line_wants(s, id, "taxi xxdk/27", icao), 1);
    T_EQ_STR(icao, "XXDK");
    T_EQ_INT(sbx_sim_line_wants(s, id, "in 20 taxi @xxdk/a1", icao), 1);
    T_EQ_STR(icao, "XXDK");
    T_EQ_INT(sbx_sim_line_wants(s, 0, "arrivals xxdk 3", icao), 1);
    T_EQ_INT(sbx_sim_line_wants(s, id, "taxi xxdc/28L", icao), 0);
    T_EQ_INT(sbx_sim_line_wants(s, id, "taxi b xxqq/28L", icao), 0); /* nobody knows that one */
    T_EQ_INT(sbx_sim_line_wants(s, id, "rte xxdk/27 lumix", icao), 0);
    T_EQ_INT(sbx_sim_line_wants(s, 0, "add i h j 28R 20 H/B742/A", icao), 0);
    T_EQ_INT(sbx_sim_line_wants(s, id, "say xxdk/27", icao), 0);
    T_EQ_INT(sbx_sim_line_wants(s, id, "no such thing", icao), 0);
    T_EQ_INT(sbx_sim_line_wants(s, id, "", icao), 0);
    OK(0, "add i h j 28R 20 H/B742/A");
    /* in the air: its approach is not one of XXDC */
    up = between(s);
    OK(up, "fp a320 140 xxdb ostim xxdb");
    NO(up, "rwy xxdc/28L", play_text(TE(sweatbox_navcmd_rwy_elsewhere), "XXDC", "XXDB"));
    T_EQ_STR(play_at(s, up)->at, "XXDB");
    NO(up, "app xxdc/ils99", "");
    T_EQ_STR(play_at(s, up)->at, "XXDB"); /* refused: as it was */
    sbx_sim_free(s);
}

/* ---- from one to the other ----------------------------------------------------------------------------------- */

static double miles(const sbx_sim *s, uint32_t id, const char *icao)
{
    int k = sim_slot(s, icao);
    return sbx_dist_nm(play_at(s, id)->pos, sim_field_of(s, k >= 0 ? (unsigned)k : 0)->g.pl.o);
}

/* Nobody works at XXDC: its airport is asked for in time, it lands there and leaves the session. */
static void by_itself(int load)
{
    sbx_sim *s = worlds_one(3, 0);
    sbx_need need[4];
    uint32_t id = worlds_leaves(s);
    double nm = 0.0, left = 3000.0;
    int asked = 0;
    T_CASE("a flight to an airport that nobody works");
    play_heard[0] = '\0';
    PLAY_WHILE(sbx_sim_get(s, id) != NULL, left) {
        char at[8];
        worlds_smooth_step(s, id);
        if (sbx_sim_needs(s, need, 4) > 0 && !asked) {
            sbx_pt o = need[0].pos;
            asked = 1;
            T_EQ_STR(need[0].icao, "XXDC");
            T_EQ_INT(need[0].why, SBX_NEED_INBOUND);
            nm = sbx_dist_nm(o, play_at(s, id)->pos);
            T_ASSERT(nm < 40.0 && nm > 39.0);
            if (load) {
                worlds_add_twin(s);
                T_EQ_INT(sbx_sim_needs(s, need, 4), 0);
            }
        }
        if (load && asked && sbx_sim_get(s, id) != NULL && nm > 0.0) { /* from the first look at who belongs where on */
            play_run(s, 5);
            copy_str(at, sizeof at, play_at(s, id)->at);
            T_EQ_STR(at, "XXDC");
            nm = 0.0;
        }
    }
    T_ASSERT(asked);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_notice_landed_elsewhere), "XXDC")));
    sbx_sim_free(s);
}

/* Somebody works there: it waits for a clearance, lands, and stays. how: 0 from the beginning, 1 somebody begins on its way, 2 nobody does,
 * but it is cleared there: then it is an instructor's until it is gone. */
static void worked(int how)
{
    sbx_sim *s = worlds_one(3, 1);
    uint32_t id;
    T_CASE("a flight to an airport that somebody works");
    if (how == 0)
        T_EQ_INT(sbx_sim_work(s, "xxdc", 1), 0);
    id = worlds_leaves(s);
    PLAY_WHILE(miles(s, id, "XXDC") > 35.0, 1500)
        worlds_smooth_step(s, id);
    T_EQ_STR(play_at(s, id)->at, "XXDC");
    if (how == 1)
        T_EQ_INT(sbx_sim_work(s, "xxdc", 1), 0);
    if (how != 2) { /* it holds where its route ends, until somebody says more */
        double left;
        for (left = 900.0; left > 0.0 && play_at(s, id)->waits != SBX_WAITS_YOU; left -= DT)
            worlds_smooth_step(s, id);
        T_EQ_INT(play_at(s, id)->waits, SBX_WAITS_YOU);
    }
    OK(id, "app ils28l");
    PLAY_WHILE(play_at(s, id)->st != SBX_ST_FINAL, 2500)
        worlds_smooth_step(s, id);
    T_EQ_STR(play_at(s, id)->runway, "28L");
    OK(id, "cl");
    UNTIL(id, SBX_ST_CLEAR, 600);
    T_EQ_STR(play_at(s, id)->at, "XXDC");
    OK(id, "taxi @S5");
    UNTIL(id, SBX_ST_PARKED, 1200);
    T_EQ_STR(play_at(s, id)->on, "S5");
    T_EQ_INT(play_cmd(s, 0, "ops xxdc"), 0);
    T_EQ_INT(s->st.ops[1][0], 1);
    T_EQ_INT(s->st.ops[1][1], 0);
    T_EQ_INT(s->st.ops[0][1], 1);
    sbx_sim_free(s);
}

/* Nobody works there any more while it holds for a clearance: it goes on and lands. */
static void left_alone(void)
{
    sbx_sim *s = worlds_one(3, 1);
    uint32_t id;
    T_CASE("an airport that nobody works any more");
    T_EQ_INT(sbx_sim_work(s, "xxdc", 1), 0);
    id = worlds_leaves(s);
    PLAY_WHILE(play_at(s, id)->waits != SBX_WAITS_YOU, 2000)
        worlds_smooth_step(s, id);
    T_EQ_INT(sbx_sim_work(s, "xxdc", 0), 0);
    T_EQ_INT(play_at(s, id)->waits, SBX_WAITS_NO);
    play_heard[0] = '\0';
    PLAY_WHILE(sbx_sim_get(s, id) != NULL, 3000)
        worlds_smooth_step(s, id);
    T_ASSERT(play_was_heard(play_text(TE(sweatbox_notice_landed_elsewhere), "XXDC")));
    sbx_sim_free(s);
}

/* Aircraft at two airports have nothing to do with each other. */
static void apart(void)
{
    sbx_sim *s = worlds_one(12, 1);
    uint32_t a = play_add(s, "i l j @S1 a320"), b = play_add(s, "i l j @xxdc/S1 a320"), c = play_add(s, "v s p 28L 4"), d = play_add(s, "v s p xxdc/28L 3");
    const char *cs = play_text("%s", play_at(s, b)->callsign), *down = play_text("%s", play_at(s, d)->callsign);
    T_CASE("two that are at different airports");
    OK(a, "taxi 28L");
    OK(b, "taxi 28L");
    NO(a, play_text("giveway %s", cs), play_text(TE(sweatbox_refused_first_apart), cs));
    NO(a, play_text("follow %s", cs), play_text(TE(sweatbox_refused_first_apart), cs));
    OK(a, play_text("giveway %s taxi 28R", cs)); /* it taxies, and there is nobody to wait for */
    T_ASSERT(play_like(play_said, play_text(TE(sweatbox_answer_first_apart), cs)));
    NO(c, play_text("follow %s", down), play_text(TE(sweatbox_refused_after_not_landing), down));
    sbx_sim_free(s);
}

/* It was told a heading as a number: that stays the same, also where the variation is another one. */
static void heading(void)
{
    sbx_sim *s = worlds_one(4, 1);
    uint32_t id = play_add(s, "i l j -123 14 5000 a320");
    double hdg;
    T_CASE("a heading from one to the other");
    OK(id, "fh 123");
    play_run(s, 100);
    hdg = play_at(s, id)->hdg;
    T_EQ_STR(play_at(s, id)->at, "XXDB");
    PLAY_WHILE(strcmp(play_at(s, id)->at, "XXDC") != 0, 900)
        worlds_smooth_step(s, id);
    T_ASSERT(miles(s, id, "XXDC") < 30.0 && miles(s, id, "XXDB") > miles(s, id, "XXDC") + 5.0);
    T_ASSERT(fabs(play_at(s, id)->want_hdg - 123.0) < 1e-6);
    play_run(s, 20);
    T_ASSERT(fabs(sbx_angle(hdg, play_at(s, id)->hdg) - (NAV_TWIN_VAR - NAV_WORLD_VAR)) < 0.1);
    T_ASSERT(play_like(play_at(s, id)->status, play_text(TE(sweatbox_status_heading), 123)));
    /* and what it is told now is about that one */
    OK(id, "app ils10l");
    T_EQ_STR(play_at(s, id)->approach, "I10L");
    /* back, as it came: where it took off is not known, so it is here */
    OK(id, "return");
    T_EQ_STR(play_at(s, id)->at, "XXDC");
    sbx_sim_free(s);
}

/* "return" alone is to where it took off. */
static void returns(void)
{
    sbx_sim *s = worlds_one(3, 1);
    uint32_t id = worlds_leaves(s);
    T_CASE("back to where it took off");
    PLAY_WHILE(strcmp(play_at(s, id)->at, "XXDC") != 0, 1500)
        worlds_smooth_step(s, id);
    OK(id, "return");
    T_EQ_STR(play_at(s, id)->at, "XXDB");
    T_EQ_STR(play_at(s, id)->arr, "XXDB");
    T_ASSERT(play_like(play_said, TE(sweatbox_navcmd_return_app)));
    play_run(s, 20);
    T_EQ_STR(play_at(s, id)->at, "XXDB");
    OK(id, "return xxdc/28L");
    T_EQ_STR(play_at(s, id)->at, "XXDC");
    T_EQ_STR(play_at(s, id)->arr, "XXDC");
    sbx_sim_free(s);
}

/* ---- which ones there are --------------------------------------------------------------------------------------- */

static void in_and_out(void)
{
    sbx_sim *s = worlds_one(8, 1);
    sbx_need need[4];
    sbx_apt a;
    uint32_t id, low;
    char icao[8];
    int i;
    T_CASE("airports are put in and taken out");
    T_ASSERT(worlds_place(s, "XXDB")->primary && worlds_place(s, "XXDB")->worked && !worlds_place(s, "XXDC")->primary && !worlds_place(s, "XXDC")->worked);
    T_EQ_INT(sbx_sim_drop_field(s, "xxdb"), -1); /* the first one stays */
    T_EQ_INT(sbx_sim_drop_field(s, "xxqq"), 0);
    T_EQ_INT(sbx_sim_work(s, "xxqq", 1), -1);
    T_EQ_INT(sbx_sim_work(s, "xxdb", 0), -1); /* somebody works somewhere */
    T_EQ_INT(sbx_sim_drop_field(s, "xxdc"), 0);
    T_ASSERT(worlds_place(s, "XXDC") == NULL);
    worlds_add_twin(s);
    T_EQ_INT(sbx_sim_work(s, "xxdc", 1), 0);
    T_EQ_INT(sbx_sim_work(s, "xxdb", 0), 0);
    T_EQ_INT(sbx_sim_drop_field(s, "xxdc"), -1); /* it is worked */
    T_EQ_INT(sbx_sim_work(s, "xxdb", 1), 0);
    T_EQ_INT(sbx_sim_work(s, "xxdc", 0), 0);
    /* somebody adds an aircraft: then they work there */
    id = play_add(s, "v s p xxdc/28L 6");
    T_ASSERT(worlds_place(s, "XXDC")->worked);
    T_EQ_INT(worlds_place(s, "XXDC")->aircraft, 1);
    T_EQ_INT(sbx_sim_work(s, "xxdc", 0), 0);
    T_EQ_INT(sbx_sim_drop_field(s, "xxdc"), -1);
    T_EQ_INT(nav_world_twin_apt(&a), 0); /* another layout while an aircraft has numbers of the present one */
    T_EQ_INT(worlds_add(s, &a), -1);
    play_run(s, 12);
    OK(id, "del");
    T_EQ_INT(sbx_sim_drop_field(s, "xxdc"), -1); /* `back` can bring it back */
    OK(0, "back 10");
    T_EQ_INT(worlds_place(s, "XXDC")->aircraft, 1);
    OK(id, "del");
    T_EQ_INT(nav_world_twin_apt(&a), 0);
    T_EQ_INT(worlds_add(s, &a), 0); /* now it can have one: nobody goes back to before */
    T_EQ_INT(sbx_sim_drop_field(s, "xxdc"), 0);
    /* one without a flight plan, low beside an airport that the data has */
    low = play_add(s, "v s p -123 53 2500");
    T_EQ_INT(sbx_sim_needs(s, need, 4), 1);
    T_EQ_STR(need[0].icao, "XXDC");
    T_EQ_INT(need[0].why, SBX_NEED_LOW);
    OK(low, "del");
    T_EQ_INT(sbx_sim_needs(s, need, 4), 0);
    low = play_add(s, "i s p -123 53 2500"); /* one that goes somewhere only passes there */
    T_EQ_INT(sbx_sim_amend(s, low, NULL, NULL, "XXDB", -1, 0, NULL, NULL), 0);
    T_EQ_INT(sbx_sim_needs(s, need, 4), 0);
    OK(low, "del");
    /* sixteen, and the one that was not needed for the longest time goes */
    for (i = 1; i < SBX_SIM_FIELDS; i++) {
        snprintf(icao, sizeof icao, "XXH%c", 'A' + i);
        T_EQ_INT(worlds_add_far(s, icao, 100.0 * i), 0);
    }
    T_EQ_INT(sbx_sim_places(s, (sbx_sim_place[SBX_SIM_FIELDS]){{0}}), SBX_SIM_FIELDS);
    sbx_sim_here(s, "XXHB");
    id = play_add(s, "i l j @S1 a320");
    play_run(s, 6);
    OK(id, "del");
    play_run(s, 11);
    T_EQ_INT(worlds_add_far(s, "XXHZ", 1700.0), 0);
    T_ASSERT(worlds_place(s, "XXHZ") != NULL && worlds_place(s, "XXHB") != NULL);
    T_EQ_INT(sbx_sim_places(s, (sbx_sim_place[SBX_SIM_FIELDS]){{0}}), SBX_SIM_FIELDS);
    for (i = 1; i < SBX_SIM_FIELDS; i++) {
        snprintf(icao, sizeof icao, "XXH%c", 'A' + i);
        (void)sbx_sim_work(s, icao, 1);
    }
    T_EQ_INT(sbx_sim_work(s, "XXHZ", 1), 0);
    T_EQ_INT(worlds_add_far(s, "XXHY", 1800.0), -1); /* all are worked */
    sbx_sim_free(s);
}

static int version_of(const sbx_sim *s)
{
    static const char head[] = "openfsd sweatbox session ";
    buf x;
    int v = 0;
    buf_init(&x, 1u << 22);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    if (x.len > sizeof head && memcmp(x.p, head, sizeof head - 1u) == 0)
        v = x.p[sizeof head - 1u] - '0';
    buf_free(&x);
    return v;
}

/* A session with one airport in use is saved as ever, whatever else is loaded: an openfsd that knows one airport reads it. */
static void saved(void)
{
    sbx_sim *s = worlds_one(9, 1), *one = worlds_one(9, 0), *t;
    sbx_sim_config cfg;
    buf x, y;
    uint32_t id;
    char err[200] = "";
    T_CASE("what is saved");
    buf_init(&x, 1u << 22);
    buf_init(&y, 1u << 22);
    worlds_fill(s, 9);
    worlds_fill(one, 9);
    play_run(s, 60);
    sbx_check_init(&play_check);
    play_run(one, 60);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    T_EQ_INT(sbx_sim_save(one, &y), 0);
    T_ASSERT(x.len == y.len && memcmp(x.p, y.p, x.len) == 0);
    memset(&cfg, 0, sizeof cfg);
    t = sbx_sim_new(&cfg);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    T_EQ_INT(sbx_sim_count(t), sbx_sim_count(s));
    sbx_sim_free(t);
    sbx_sim_free(one);
    /* each of these alone is enough for the other format, and without them it is the old one again */
    T_EQ_INT(sbx_sim_work(s, "xxdc", 1), 0);
    T_EQ_INT(version_of(s), 3);
    T_EQ_INT(sbx_sim_work(s, "xxdc", 0), 0);
    T_EQ_INT(version_of(s), 2);
    id = play_add(s, "i l j xxdc/28L 6");
    T_EQ_INT(sbx_sim_work(s, "xxdc", 0), 0);
    T_EQ_INT(version_of(s), 3);
    OK(id, "del");
    T_EQ_INT(version_of(s), 2);
    OK(0, "in 60 add i l j xxdc/28L 6");
    T_EQ_INT(version_of(s), 3);
    buf_free(&x);
    buf_free(&y);
    sbx_sim_free(s);
}

/* Top altitudes are by airport, and stay when it is not loaded. */
static void tops(void)
{
    sbx_sim *s = worlds_one(10, 1);
    uint32_t id;
    T_CASE("top altitudes of each airport");
    OK(0, "topalt lumi 9000");
    OK(0, "topalt xxdc/lumi 7000");
    T_EQ_INT(fms_top_set(s, "XXDB", "LUMI1A"), 9000);
    T_EQ_INT(fms_top_set(s, "XXDC", "LUMI1A"), 7000);
    T_EQ_INT(sbx_sim_drop_field(s, "xxdc"), 0);
    T_EQ_INT(fms_top_set(s, "XXDC", "LUMI1A"), 7000);
    worlds_add_twin(s);
    id = play_add(s, "i l j @xxdc/S1 a320 rte LUMI1A LUMIX");
    T_ASSERT(play_at(s, id)->sid_top == 7000.0);
    OK(0, "topalt xxdc/lumi 8000");
    T_ASSERT(play_at(s, id)->sid_top == 8000.0);
    id = play_add(s, "i l j @S1 a320 rte LUMI1A LUMIX");
    T_ASSERT(play_at(s, id)->sid_top == 9000.0);
    sbx_sim_free(s);
}

/* A clearance goes by the airport that the aircraft leaves: its procedures, runways and top altitudes. */
static void clears_there(void)
{
    sbx_sim *s = worlds_one(11, 1);
    uint32_t here, there;
    double most = 0.0;
    int i;
    T_CASE("an IFR clearance at the farther airport");
    OK(0, "topalt lumi 9000");
    OK(0, "topalt xxdc/lumi 7000");
    here = play_add(s, "i l j @S1 a320 rte LUMI1A LUMIX KUGAN");
    there = play_add(s, "i l j @xxdc/S1 a320 rte LUMI1A LUMIX KUGAN");
    T_EQ_INT(play_at(s, here)->clearance, SBX_CLR_WAITS);
    T_EQ_INT(play_at(s, there)->clearance, SBX_CLR_WAITS);
    OK(there, "clr sid lumi1a cvia sq 4321");
    T_EQ_INT(play_at(s, there)->clearance, SBX_CLR_GIVEN);
    T_EQ_INT(play_at(s, here)->clearance, SBX_CLR_WAITS);
    T_EQ_STR(play_at(s, there)->at, NAV_TWIN);
    T_ASSERT(play_at(s, there)->sid_top == 7000.0);
    OK(here, "clr sid lumi1a cvia sq 4322");
    T_ASSERT(play_at(s, here)->sid_top == 9000.0);
    OK(there, "taxi 28L cross 16");
    OK(there, "cto");
    for (i = 0; i < 1500 && sbx_sim_get(s, there) != NULL; i++) {
        play_run(s, 1);
        if (sbx_sim_get(s, there) != NULL)
            most = fmax(most, play_at(s, there)->alt_ft);
    }
    if (!(most > 6900.0 && most < 7060.0))
        t_fail(__FILE__, __LINE__, "it climbed to %.0f ft, want 7000", most);
    t_checks++;
    sbx_sim_free(s);
}

/* ---- anything at all ---------------------------------------------------------------------------------------- */

/* What has to be true of the airports after everything. */
static void sound(const sbx_sim *s, const char *after)
{
    unsigned k, n = 0;
    size_t i;
    const char *bad = NULL;
    for (k = 0; k < SBX_SIM_FIELDS; k++)
        n += s->slot[k].f != NULL;
    if (n != s->nfield || s->at != s->primary || s->f != s->slot[s->primary].f || s->slot[s->here].f == NULL || s->named || sim_worked_fields(s) == 0)
        bad = "the airports";
    for (i = 0; i < s->st.n; i++)
        if (s->slot[s->st.a[i].slot].f == NULL || strcmp(s->st.a[i].pub.at, s->slot[s->st.a[i].slot].f->apt.icao) != 0)
            bad = s->st.a[i].pub.callsign;
    for (i = 0; i < s->st.nw; i++)
        if (s->slot[s->st.w[i].slot].f == NULL)
            bad = "one to come";
    for (i = 0; i < s->st.nl; i++)
        if (s->slot[s->st.l[i].slot].f == NULL)
            bad = s->st.l[i].line->text;
    t_checks++;
    if (bad != NULL)
        t_fail(__FILE__, __LINE__, "%s, after %s", bad, after);
}

/* Loads what was saved: how many airports there are then. */
static size_t save_and_load(sbx_sim *s)
{
    sbx_sim_place was[SBX_SIM_FIELDS];
    size_t n = sbx_sim_places(s, was), i;
    buf x;
    int version = version_of(s);
    char err[200] = "";
    buf_init(&x, 1u << 23);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    T_EQ_INT(sbx_sim_load(s, buf_slice(&x), err, sizeof err), 0);
    T_EQ_STR(err, "");
    s->st.paused = 0;
    buf_free(&x);
    for (i = 0; i < n && version == 3; i++) {
        const sbx_sim_place *p = worlds_place(s, was[i].icao);
        T_ASSERT(p != NULL && p->worked == was[i].worked && p->aircraft == was[i].aircraft && p->inbound == was[i].inbound && p->waiting == was[i].waiting);
    }
    T_EQ_INT(sbx_sim_places(s, was), version == 3 ? n : 1u);
    return s->nfield;
}

/* A command that is refused leaves the aircraft at its airport. */
static void any_cmd(sbx_sim *s, uint32_t id, const char *line)
{
    char at[8] = "";
    if (id != 0)
        copy_str(at, sizeof at, play_at(s, id)->at);
    if (play_cmd(s, id, line) == 0 || id == 0)
        return;
    t_checks++;
    if (strcmp(at, play_at(s, id)->at) != 0)
        t_fail(__FILE__, __LINE__, "\"%s\" was refused, and it is at %s now: %s", line, play_at(s, id)->at, play_said);
}

/* Returns how often it was saved with several airports. */
static uint32_t anything(uint32_t seed, unsigned steps)
{
    static const char *const more[] = {"XXDC", "XXHA", "XXHB", "XXHC"};
    sbx_sim *s = worlds_one(seed, 1);
    uint32_t v = seed * 7919u, x, saves = 0;
    unsigned i;
    char line[160];
    T_CASE("anything at any airport");
    for (i = 0; i < steps; i++) {
        const char *icao = more[worlds_dice(&v, 4)], *what = "a step";
        size_t n = sbx_sim_count(s);
        uint32_t id = n > 0 ? sbx_sim_at(s, worlds_dice(&v, (uint32_t)n))->id : 0;
        x = worlds_dice(&v, 1000);
        play_heard[0] = '\0';
        if (x < 40 || n < 3u) {
            const char *f = worlds_fleet(&v);
            size_t k = strcspn(f, "@2-");
            if (n > 18u)
                snprintf(line, sizeof line, "del");
            else if (worlds_dice(&v, 2) == 0 || f[k] == '\0' || strncmp(f, "add", 3) != 0)
                snprintf(line, sizeof line, "%s", f);
            else
                snprintf(line, sizeof line, "%.*s%s/%s", (int)k, f, icao, f + k);
            any_cmd(s, n > 18u ? id : 0, what = line);
        } else if (x < 200) {
            any_cmd(s, id, what = worlds_told(&v));
        } else if (x < 340) {
            snprintf(line, sizeof line, "%s", with[worlds_dice(&v, WITH)].named);
            if (strstr(line, "xxdc") != NULL && worlds_dice(&v, 2) == 0)
                memcpy(strstr(line, "xxdc"), icao, 4);
            any_cmd(s, id, what = line);
        } else if (x < 341) {
            snprintf(line, sizeof line, "back %u", 1u + (unsigned)worlds_dice(&v, 90));
            (void)play_cmd(s, 0, what = line);
        } else if (x < 350 && sim_slot(s, icao) < 0) {
            what = "loading";
            if (strcmp(icao, "XXDC") == 0)
                worlds_add_twin(s);
            else
                T_EQ_INT(worlds_add_far(s, icao, 25.0 * (icao[3] - 'A' + 1)), 0);
        } else if (x < 362) {
            what = "unloading";
            (void)sbx_sim_drop_field(s, icao);
        } else if (x < 368) {
            what = "work";
            (void)sbx_sim_work(s, worlds_dice(&v, 4) == 0 ? "XXDB" : icao, (int)worlds_dice(&v, 3) == 0);
        } else if (x < 372) {
            sbx_sim_here(s, icao);
        } else if (x < 376) {
            what = "saving";
            if (worlds_dice(&v, 4) == 0) { /* then there is only the first one */
                (void)play_cmd(s, 0, "delall");
                T_ASSERT(sbx_sim_work(s, "XXDB", 1) == 0);
                for (n = 0; n < sizeof more / sizeof *more; n++)
                    (void)sbx_sim_work(s, more[n], 0);
                sbx_sim_here(s, "");
                worlds_fill(s, seed + i);
            }
            saves += save_and_load(s) > 1u;
        } else if (x < 380) {
            sbx_need need[3];
            sbx_sim_place v2[SBX_SIM_FIELDS];
            sbx_air air;
            sbx_issues is;
            sbx_issues_init(&is);
            (void)sbx_sim_needs(s, need, 3);
            T_ASSERT(sbx_sim_places(s, v2) == s->nfield);
            sbx_air_init(&air);
            T_EQ_INT(sbx_sim_to_scenario(s, &air), 0);
            what = "scenario";
            if (n < 8u && air.n > 0)
                (void)sbx_sim_add_scenario(s, &air, &is);
            sbx_air_free(&air);
            sbx_issues_free(&is);
        } else if (x < 382) {
            snprintf(line, sizeof line, "wind %s %u/%u", icao, 10u * (1u + (unsigned)worlds_dice(&v, 36)), (unsigned)worlds_dice(&v, 40));
            (void)play_cmd(s, 0, what = line);
        }
        sound(s, what);
        if (s->st.paused && worlds_dice(&v, 20) == 0)
            (void)play_cmd(s, 0, "un");
        if (!s->st.paused)
            play_step(s);
        else {
            sbx_sim_step(s);
            sbx_check_init(&play_check);
        }
        sound(s, "a step");
    }
    sbx_sim_free(s);
    return saves;
}

void suite_sbx_fields(void)
{
    uint32_t i, saves = 0;
    size_t w, all = 0;
    for (i = 1; i <= 8; i++)
        twins(i, 300.0, i > 4u);
    T_ASSERT(n_done > n_told / 5u); /* the more is done, the more is compared */
    table();
    for_none();
    for (i = 1; i <= 6 || (i <= 60 && all < WITH); i++) {
        prefixes(i, 300.0);
        for (w = all = 0; w < WITH; w++)
            all += named_done[w];
    }
    T_CASE("each was done at least once");
    for (w = 0; w < WITH; w++) {
        t_checks++;
        if (!named_done[w])
            t_fail(__FILE__, __LINE__, "\"%s\" was always refused", with[w].named);
    }
    goes_there();
    cleared_there();
    stays_there();
    by_itself(0);
    by_itself(1);
    worked(0);
    worked(1);
    worked(2);
    left_alone();
    apart();
    heading();
    returns();
    in_and_out();
    saved();
    tops();
    clears_there();
    for (i = 1; i <= 10; i++)
        saves += anything(i, 10000);
    T_ASSERT(saves > 100u);
}
