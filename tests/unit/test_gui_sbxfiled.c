/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* A flight plan as text and back (gui/sbxfiled.h): what the box shows, the command that comes of it, and that an aircraft which
 * gets its own text back flies the same way as before. */
#include <stdio.h>
#include <string.h>

#include "gui/sbxfiled.h"
#include "gui/sbxtry.h"
#include "nav_world.h"
#include "sbx_play.h"
#include "suites.h"

static v2_sbx_aircraft plane(const char *dep, const char *route, const char *arr)
{
    v2_sbx_aircraft a;
    size_t n = strlen(route);
    memset(&a, 0, sizeof a);
    snprintf(a.callsign, sizeof a.callsign, "EIN123");
    snprintf(a.type, sizeof a.type, "A320");
    snprintf(a.dep, sizeof a.dep, "%s", dep);
    snprintf(a.arr, sizeof a.arr, "%s", arr);
    snprintf(a.route, sizeof a.route, "%.255s", route);
    snprintf(a.route_rest, sizeof a.route_rest, "%.256s", n > 255u ? route + 255 : "");
    a.rules = 'I';
    a.cruise_ft = 34000;
    a.want_alt = a.want_hdg = a.want_kt = -1;
    return a;
}

static void line_is(const v2_sbx_aircraft *a, const sbx_nav *n, const char *route, const char *level, int rc, const char *want)
{
    sbf_plan p;
    char out[600];
    sbf_of(a, NULL, &p);
    snprintf(p.route, sizeof p.route, "%s", route);
    snprintf(p.level, sizeof p.level, "%s", level);
    T_EQ_INT(sbf_line(&p, a, n, "EIDW", out, sizeof out), rc);
    T_EQ_STR(out, want);
}

static void test_text(void)
{
    v2_sbx_aircraft a = plane("EIDW", "NEVRI UL975 LIFFF", "EGLL");
    sbf_plan p, q;
    char out[600], all[600], dep[8], arr[8];
    size_t i;
    T_CASE("sbxfiled: what is filed");
    sbf_of(&a, NULL, &p);
    T_EQ_STR(p.route, "EIDW NEVRI UL975 LIFFF EGLL");
    T_EQ_STR(p.level, "FL340");
    T_EQ_STR(p.type, "A320");
    T_EQ_INT(p.vfr, 0);
    T_EQ_INT(sbf_line(&p, &a, NULL, "EIDW", out, sizeof out), SBF_OK);
    T_EQ_STR(out, "fp a320 340 eidw nevri ul975 lifff egll");
    q = p;
    snprintf(q.route, sizeof q.route, "  eidw nevri  ul975\nlifff egll ");
    T_ASSERT(sbf_same(&p, &q));
    snprintf(q.level, sizeof q.level, "FL360");
    T_ASSERT(!sbf_same(&p, &q));
    q = p;
    q.vfr = 1;
    T_ASSERT(!sbf_same(&p, &q));
    T_EQ_INT(sbf_line(&q, &a, NULL, "EIDW", out, sizeof out), SBF_OK);
    T_ASSERT(strncmp(out, "vp a320", 7) == 0);

    T_CASE("sbxfiled: little is filed, or nothing");
    a = plane("EIDW", "", "EIDW");
    a.rules = 'V';
    a.cruise_ft = 0;
    a.alt_ft = 2380;
    sbf_of(&a, NULL, &p);
    T_EQ_STR(p.route, "EIDW DCT EIDW");
    T_EQ_STR(p.level, "2500");
    a.want_alt = 1500;
    sbf_of(&a, NULL, &p);
    T_EQ_STR(p.level, "1500");
    T_EQ_INT(sbf_line(&p, &a, NULL, "EIDW", out, sizeof out), SBF_OK);
    T_EQ_STR(out, "vp a320 1500 eidw dct eidw");
    a = plane("", "", "");
    a.on_ground = 1;
    a.cruise_ft = 0;
    sbf_of(&a, NULL, &p);
    T_EQ_STR(p.route, "");
    T_EQ_STR(p.level, "");
    T_EQ_INT(sbf_line(&p, &a, NULL, "EIDW", out, sizeof out), SBF_EMPTY);
    line_is(&a, NULL, "eick", "", SBF_LEVEL, "");
    line_is(&a, NULL, "eick", "90", SBF_OK, "fp a320 9000 eidw eick");

    T_CASE("sbxfiled: what somebody may type");
    a = plane("EIDW", "NEVRI", "EGLL");
    line_is(&a, NULL, "nevri lifff", "fl240", SBF_OK, "fp a320 240 eidw nevri lifff egll"); /* without airports: those it has */
    line_is(&a, NULL, "nevri lifff eham", "24000", SBF_OK, "fp a320 240 eidw nevri lifff eham");
    line_is(&a, NULL, "eick nevri lifff egll", "8500", SBF_OK, "fp a320 8500 eick nevri lifff egll");
    line_is(&a, NULL, "eham", "a045", SBF_OK, "fp a320 4500 eidw eham");
    line_is(&a, NULL, "EIDW, NEVRI; LIFFF, EGLL/27R", "F350", SBF_OK, "fp a320 350 eidw nevri lifff egll");
    line_is(&a, NULL, "eidw nevri/n0450f350 ul975 lifff.lifff1x egll", "340", SBF_OK, "fp a320 340 eidw nevri/n0450f350 ul975 lifff.lifff1x egll");
    line_is(&a, NULL, " \n ", "340", SBF_EMPTY, "");
    line_is(&a, NULL, "nevri", "", SBF_LEVEL, "");
    line_is(&a, NULL, "nevri", "high", SBF_LEVEL, "");
    line_is(&a, NULL, "nevri", "70000", SBF_LEVEL, "");
    line_is(&a, NULL, "nevri", "340 5", SBF_LEVEL, "");
    line_is(&a, NULL, "nevri", "0", SBF_LEVEL, "");
    sbf_of(&a, NULL, &p);
    p.type[0] = '\0';
    T_EQ_INT(sbf_line(&p, &a, NULL, "EIDW", out, sizeof out), SBF_TYPE);
    snprintf(p.type, sizeof p.type, "a 320");
    T_EQ_INT(sbf_line(&p, &a, NULL, "EIDW", out, sizeof out), SBF_TYPE);

    T_CASE("sbxfiled: a long one is there in full, and one too long is not sent");
    for (i = 0, all[0] = '\0'; strlen(all) < 440u; i++)
        snprintf(all + strlen(all), sizeof all - strlen(all), "%sABC%c%c", i > 0 ? " " : "", (char)('A' + i % 26u), (char)('A' + i / 26u));
    a = plane("EIDW", all, "EGLL");
    sbf_route(&a, out, sizeof out);
    T_EQ_STR(out, all);
    sbf_of(&a, NULL, &p);
    T_EQ_INT((int)strlen(p.route), (int)strlen(all) + 10);
    T_EQ_INT(sbf_line(&p, &a, NULL, "EIDW", out, sizeof out), SBF_OK);
    for (; strlen(p.route) < sizeof p.route - 6u;)
        snprintf(p.route + strlen(p.route), sizeof p.route - strlen(p.route), " LIFFF");
    T_EQ_INT(sbf_line(&p, &a, NULL, "EIDW", out, sizeof out), SBF_LONG);
    T_EQ_STR(out, "");

    T_CASE("sbxfiled: which names are airports");
    {
        const sbx_nav *n = nav_world();
        a = plane("EIDW", "LUMIX", "XXDB");
        line_is(&a, n, "xxdb lumix xxdk", "90", SBF_OK, "fp a320 9000 xxdb lumix xxdk");
        line_is(&a, n, "lumix ux14", "90", SBF_OK, "fp a320 9000 eidw lumix ux14 xxdb"); /* an airway */
        line_is(&a, n, "lumix egll", "90", SBF_OK, "fp a320 9000 eidw lumix egll");      /* beyond what the data has */
        sbf_of(&a, NULL, &p);
        snprintf(p.route, sizeof p.route, "lumix egll");
        sbf_ends(&p, &a, n, "XXDB", dep, arr);
        T_EQ_STR(dep, "EIDW");
        T_EQ_STR(arr, "EGLL");
        sbx_nav_drop(n);
    }
}

/* ---- and in the simulation ------------------------------------------------------------------------------ */

static void records(const sbx_sim *s, uint32_t id, v2_sbx_aircraft *a, v2_sbx_fms *f)
{
    static sbx_fms w;
    const sbx_ac *c = play_at(s, id);
    *a = plane(c->dep, c->route, c->arr);
    a->rerouted = c->rerouted != 0;
    a->cruise_ft = (uint32_t)c->cruise_ft;
    memset(f, 0, sizeof *f);
    if (sbx_sim_fms(s, id, &w))
        sbt_plan(&w, f);
}

/* The names that it still flies to before its approach. */
static void to_come(const v2_sbx_fms *f, char *out, size_t cap)
{
    size_t i;
    out[0] = '\0';
    for (i = 0; i < f->nleg; i++)
        if (!(f->leg[i].flags & V2_SBX_L_DONE) && f->leg[i].sec < 3 && f->leg[i].name[0] != '(')
            snprintf(out + strlen(out), cap - strlen(out), "%s ", f->leg[i].name);
}

static void text_after(const char *const *said, const char *want, const char *flies)
{
    sbx_apt apt;
    sbx_sim *s;
    char before[1200], after[1200], line[600];
    v2_sbx_aircraft a;
    static v2_sbx_fms f;
    sbf_plan p;
    uint32_t id;
    const sbx_nav *n = nav_world();
    size_t i;
    T_EQ_INT(nav_world_apt(&apt), 0);
    s = play_start_on(&apt, 7);
    sbx_sim_set_nav(s, n, "");
    id = play_add(s, "i l j KUGAN 16000 B738");
    for (i = 0; said[i] != NULL; i++)
        OK(id, said[i]);
    records(s, id, &a, &f);
    sbf_of(&a, &f, &p);
    T_EQ_STR(p.route, want);
    to_come(&f, before, sizeof before);
    T_EQ_INT(sbf_line(&p, &a, n, "XXDB", line, sizeof line), SBF_OK);
    OK(id, line);
    T_EQ_INT(play_at(s, id)->rerouted, 0);
    records(s, id, &a, &f);
    to_come(&f, after, sizeof after);
    T_EQ_STR(after, flies != NULL ? flies : before);
    sbx_sim_free(s);
    sbx_apt_free(&apt);
    sbx_nav_drop(n);
}

static void test_flown(void)
{
    static const char *const A[] = {"fp b738 160 eidw lumix banor xxdk", NULL}, *const B[] = {"fp b738 160 eidw lumix banor xxdk", "rte lumix xdb x7 velbo", NULL},
                      *const C[] = {"fp b738 160 eidw lumix xxdb", "star lumi2r.lumix 28l", NULL}, *const D[] = {"fp b738 160 eidw lumix xxdb", "star lumi2r.lumix 28l", "expect ils 28l", NULL},
                      *const E[] = {"fp b738 160 eidw lumix banor xxdk", "dct velbo then banor", NULL};
    T_CASE("sbxfiled: the route it flies, as text and back");
    text_after(A, "EIDW LUMIX BANOR XXDK", NULL);
    text_after(B, "EIDW XDB X7 VELBO XXDK", NULL);
    text_after(C, "EIDW LUMIX LUMI2R XXDB", NULL);
    text_after(D, "EIDW LUMIX LUMI2R XXDB", NULL);
    text_after(E, "EIDW LUMIX BANOR XXDK", "BANOR XXDK "); /* the place it was sent to is not in its plan: now it flies that */
}

void suite_gui_sbxfiled(void)
{
    test_text();
    test_flown();
}
