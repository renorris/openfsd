/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include <math.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_worlds.h"

sbx_field *worlds_field(sbx_apt *a)
{
    sbx_field *f;
    buf none;
    int rc;
    buf_init(&none, 16);
    f = field_take(a, &none, &rc);
    T_ASSERT(f != NULL);
    return f;
}

int worlds_add(sbx_sim *s, sbx_apt *a)
{
    char err[200] = "";
    sbx_field *f = worlds_field(a);
    int rc = sbx_sim_add_field(s, f, err, sizeof err);
    sbx_field_drop(f);
    T_EQ_INT(rc == 0, err[0] == '\0');
    return rc;
}

void worlds_add_twin(sbx_sim *s)
{
    sbx_apt a;
    T_EQ_INT(nav_world_twin_apt(&a), 0);
    T_EQ_INT(worlds_add(s, &a), 0);
}

sbx_sim *worlds_one(uint64_t seed, int twin)
{
    const sbx_nav *n = nav_world_twin();
    sbx_apt a;
    sbx_sim *s;
    T_ASSERT(n != NULL);
    T_EQ_INT(nav_world_apt(&a), 0);
    s = play_start_on(&a, seed);
    sbx_apt_free(&a);
    sbx_sim_set_nav(s, n, "twin");
    sbx_nav_drop(n);
    if (twin)
        worlds_add_twin(s);
    return s;
}

void worlds_to_the_south(sbx_apt *a, double nm)
{
    size_t i, k;
    for (i = 0; i < a->ns; i++)
        for (k = 0; k < a->s[i].npt; k++)
            a->s[i].pt[k] = sbx_offset(a->s[i].pt[k], 180.0, nm);
}

/* The two are not the first one: that is another one far away, with other runways, stands and taxiways. */
sbx_sim *worlds_three(uint64_t seed)
{
    const sbx_nav *n = nav_world_twin();
    sbx_apt a;
    sbx_sim *s;
    play_airport(EIDW, &a);
    worlds_to_the_south(&a, 700.0);
    s = play_start_on(&a, seed);
    sbx_apt_free(&a);
    T_ASSERT(n != NULL);
    sbx_sim_set_nav(s, n, "twin");
    sbx_nav_drop(n);
    T_EQ_INT(nav_world_apt(&a), 0);
    T_EQ_INT(worlds_add(s, &a), 0);
    worlds_add_twin(s);
    sbx_sim_here(s, "XXDB");
    return s;
}

/* Numbers that a test can count on, and that have nothing to do with those of the simulation. */
uint32_t worlds_dice(uint32_t *v, uint32_t n)
{
    *v = *v * 1103515245u + 12345u;
    return (*v >> 16) % n;
}

/* What is done at each of them, before anything moves. */
static const char *const fleet[] = {"add i l j @S1 a320", "add i l j @S4 b738", "add v s p @S6 c172", "add i l j 28L 9", "add i h j 28R 14",
                                    "add v s p -200 6 2000", "add i l t 34 12", "add v s h -120 5 1500 r44", "departures 1", "add i l j 28L 20"};
#define FLEET (sizeof fleet / sizeof *fleet)

static const char *const told[] = {
    "taxi 28L cross 16", "taxi 28R", "taxi A 10L", "taxi B B2 28L", "push", "hold", "res", "cross 16", "cross 28R", "cross 28L", "hs 16", "hs B", "pos", "cto", "cto 140",
    "cto r 330", "ctomlt", "ctomrt 28R", "ctopp", "ctoc", "taxi @S5", "taxi @S3", "exit B2", "exit A2 taxi @S5", "nostop", "el", "er", "fs", "tg", "sg", "la", "cl", "cl 28L", "ga",
    "ga fh 250", "go", "fh 180", "fh 090", "tl 30", "tr 60", "tl 270", "fph", "cm 3000", "cm 5000", "cm 1500", "spd 180", "spd 140", "spd", "elc 28R", "erd 28L", "eld 28R",
    "erb 28L", "ef 28L", "ef 16", "mlt", "mrt", "ext", "tc", "td", "tb", "orbit", "ml3", "mr3", "m2", "mls", "mrs", "msa", "mna", "ps 2", "no270", "lahso 16", "dct lumix", "dct xdb",
    "app ils28l", "app ils28r", "app r28lz", "app i16", "visual 28L", "visual 28R", "expect ils28l", "expect vectors ils28r", "ptac 250 3000 ils28l", "loc 28L", "capp", "circle 16",
    "sidestep 28L", "missed", "return", "return 28L", "return ils28r", "land @S5", "land 28L", "rte lumix", "star LUMI2R.LUMIX", "sid LUMI1A.LUMIX", "rwy 28L", "rwy 10R", "at xdb cm 3000",
    "in 20 fh 200", "in 5 taxi @S1", "report 5 xdb", "at 3000 fh 270", "sq 1234", "id", "tspd 10", "tspd", "hhere", "hfix xb", "xhold", "topalt lumi", "topalt lumi 9000", "topalt lumi 5000", "level", "exp",
    "fp b738 240 xxda lumix xxdz", "clr sid lumi1a cvia sq 4321", "clr cvia 9000", "clr rw 28r cm 5000", "clr to xxdz via lumix sq 4322", "clr off", "vp", "abort", "wind", "taxi 34 hs 28L", "contact", "say hello", "where", "rejoin", "asfiled", "cvia", "dvia", "fast", "rate 2000",
};
#define TOLD (sizeof told / sizeof *told)
static const struct {
    const char *front, *back;  /* of a callsign */
} about[] = {{"visual 28L behind", ""}, {"visual 28R behind", ""}, {"follow", ""}, {"giveway", ""}, {"giveway", " taxi 28L"}, {"follow", " taxi 28R"}, {"giveway", " taxi @S3"}};
#define ABOUT (sizeof about / sizeof *about)

const char *worlds_fleet(uint32_t *v) { return fleet[worlds_dice(v, FLEET)]; }

const char *worlds_told(uint32_t *v) { return told[worlds_dice(v, TOLD)]; }

const char *worlds_about(uint32_t *v, const char *callsign)
{
    const size_t w = worlds_dice(v, ABOUT);
    return play_text("%s %s%s", about[w].front, callsign, about[w].back);
}

void worlds_fill(sbx_sim *s, uint32_t seed)
{
    size_t i;
    for (i = 0; i < FLEET; i++) {
        t_checks++;
        if (play_cmd(s, 0, play_text("seed %u", (unsigned)(seed * 100u + i))) != 0 || play_cmd(s, 0, fleet[i]) != 0)
            t_fail(__FILE__, __LINE__, "\"%s\": %s", fleet[i], play_said);
    }
}

/* An airport of that name, so far to the south. */
int worlds_add_far(sbx_sim *s, const char *icao, double nm)
{
    sbx_apt a;
    T_EQ_INT(nav_world_apt(&a), 0);
    copy_str(a.icao, sizeof a.icao, icao);
    worlds_to_the_south(&a, nm);
    return worlds_add(s, &a);
}

const sbx_sim_place *worlds_place(const sbx_sim *s, const char *icao)
{
    static sbx_sim_place v[SBX_SIM_FIELDS];
    size_t n = sbx_sim_places(s, v), i;
    for (i = 0; i < n; i++)
        if (strcmp(v[i].icao, icao) == 0)
            return &v[i];
    return NULL;
}

/* A step, and it is where its speed and track have taken it, within a foot. */
void worlds_smooth_step(sbx_sim *s, uint32_t id)
{
    const sbx_ac *a = sbx_sim_get(s, id);
    sbx_ac was;
    sbx_pt there;
    double turn;
    if (a == NULL || a->on_ground) {
        play_step(s);
        return;
    }
    was = *a;
    play_step(s);
    a = sbx_sim_get(s, id);
    if (a == NULL || a->on_ground)
        return;
    turn = sbx_angle(was.track, a->track);
    there = sbx_offset(was.pos, sbx_norm360(was.track + turn / 2.0), 0.5 * (was.gs_kt + a->gs_kt) * DT / 3600.0);
    t_checks++;
    if (sbx_dist_ft(there, a->pos) > 1.0 || fabs(a->alt_ft - was.alt_ft) > 1.0 + fmax(fabs(was.vs_fpm), fabs(a->vs_fpm)) / 60.0 * DT || a->jumps != was.jumps)
        t_fail(__FILE__, __LINE__, "%s jumps %.2f ft and %.2f ft up, at %s, before at %s: %s", a->callsign, sbx_dist_ft(there, a->pos), a->alt_ft - was.alt_ft, a->at, was.at, a->status);
}

/* From stand S1 of XXDB with a flight plan to XXDC, until it is in the air. */
uint32_t worlds_leaves(sbx_sim *s)
{
    uint32_t id = play_add(s, "i l j @S1 a320");
    OK(id, "fp a320 140 xxdb ostim xxdc");
    OK(id, "asfiled");
    OK(id, "taxi 28L cross 16");
    OK(id, "cto");
    UNTIL(id, SBX_ST_DEPARTING, 1000);
    return id;
}
