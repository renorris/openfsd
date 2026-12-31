/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The first turn after a take-off: nobody begins it before the far end of the runway, whatever leads the aircraft (a departure, the
 * rest of a route, a heading, `return`), and nobody waits much longer than that. In the invented world of nav_world.h. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_names.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/fms.h"
#include "sweatbox/internal.h"

#define LONGER_FT 3600.0     /* a jet is 400 feet up well before the end of a runway like that */

/* That runway goes on so much farther at both ends. */
static void longer(sbx_apt *a, const char *name)
{
    size_t i;
    for (i = 0; i < a->ns; i++) {
        sbx_surface *r = &a->s[i];
        if (r->kind == SBX_RUNWAY && (strcmp(r->name, name) == 0 || strcmp(r->name2, name) == 0)) {
            const double crs = sbx_bearing(r->pt[0], r->pt[r->npt - 1u]);
            r->pt[0] = sbx_offset(r->pt[0], crs + 180.0, LONGER_FT / 2.0 / NM_FT);
            r->pt[r->npt - 1u] = sbx_offset(r->pt[r->npt - 1u], crs, LONGER_FT / 2.0 / NM_FT);
            return;
        }
    }
    t_fail(__FILE__, __LINE__, "there is no runway %s", name);
}

static sbx_sim *world(void)
{
    const sbx_nav *n = nav_world();
    sbx_apt a;
    sbx_sim *s;
    T_EQ_INT(nav_world_apt(&a), 0);
    T_ASSERT(n != NULL);
    longer(&a, "28L");
    s = play_start_on(&a, 7);
    sbx_apt_free(&a);
    sbx_sim_set_nav(s, n, "world");
    sbx_nav_drop(n);
    return s;
}

/* On the runway, cleared for take-off, after these commands. */
static uint32_t takes_off(sbx_sim *s, const char *type, const char *rw, const char *fp, const char *cto)
{
    char add[64];
    uint32_t id;
    rwview v;
    ac *c;
    snprintf(add, sizeof add, "i l j -90 18 8000 %s", type);
    id = play_add(s, add);
    c = sim_get(s, id);
    T_ASSERT(c != NULL && rw_find(&s->f->g, rw, &v) == 0);
    c->nav = NAV_HEADING;
    c->pub.on_ground = 1;
    ac_place(s, c, sbx_from_xy(&s->f->g.pl, rw_at(&v, v.thr + 50.0, 0.0)), sim_field(s), v.course, 0);
    c->surf = c->rw_surf = v.surf;
    c->rw_end = v.end;
    c->pub.st = SBX_ST_POSITION;
    c->hold_alt = 0;
    ac_refresh(s, c);
    if (fp[0] != '\0')
        OK(id, fp);
    OK(id, cto);
    return id;
}

typedef struct {
    double high;             /* feet along the runway where it was 450 feet above the ground, */
    double turn;             /* and where it was five degrees off the runway's course; 1e9: never */
    double len, agl;         /* the runway's length; and how high it was when it turned */
} way_out;

/* say: told as soon as it is in the air, NULL: nothing. */
static way_out watch(sbx_sim *s, uint32_t id, const char *rw, const char *say)
{
    way_out o = {1e9, 1e9, 0.0, 0.0};
    const ac *c;
    rwview v;
    int i;
    T_EQ_INT(rw_find(&s->f->g, rw, &v), 0);
    o.len = v.len;
    for (i = 0; i < 5 * 240 && o.turn > 1e8; i++) {
        play_step(s);
        c = sim_get(s, id);
        if (c->pub.on_ground)
            continue;
        if (say != NULL) {
            OK(id, say);
            say = NULL;
        }
        if (o.high > 1e8 && c->pub.alt_ft - sim_field(s) >= 450.0)
            o.high = rw_u(&v, c->p);
        if (fabs(sbx_angle(v.course, air_way(c))) > 5.0) {
            o.turn = rw_u(&v, c->p);
            o.agl = c->pub.alt_ft - sim_field(s);
        }
    }
    return o;
}

static void test_waits(void)
{
    static const struct {
        const char *what, *type, *rw, *fp, *cto, *say;
    } T[] = {
        {"a departure that turns", "B738", "28L", "fp b738 350 xxdb lumi1a.lumix dct xxfa", "cto", NULL},
        {"the same, a turboprop", "DH8D", "28L", "fp dh8d 180 xxdb lumi1a.lumix dct xxfa", "cto", NULL},
        {"a route without a departure", "B738", "28L", "fp b738 350 xxdb dct tevka dct xxfa", "cto", NULL},
        {"a heading with the clearance", "B738", "28L", "", "cto 010", NULL},
        {"and to a side", "B738", "28L", "", "cto l 100", NULL},
        {"a small one", "C172", "28L", "", "cto 010", NULL},
        {"a heading once it is in the air", "B738", "28L", "fp b738 350 xxdb lumi1a.lumix dct xxfa", "cto", "fh 010"},
        {"a turn once it is in the air", "B738", "28L", "", "cto", "tr 010"},
        {"direct to a fix once it is in the air", "B738", "28L", "fp b738 350 xxdb lumi1a.lumix dct xxfa", "cto", "dct tevka"},
        {"back at once", "B738", "28L", "fp b738 350 xxdb lumi1a.lumix dct xxfa", "cto", "return"},
        {"the other way", "B738", "10R", "", "cto 180", NULL},
    };
    size_t i;
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        sbx_sim *s = world();
        const uint32_t id = takes_off(s, T[i].type, T[i].rw, T[i].fp, T[i].cto);
        const way_out o = watch(s, id, T[i].rw, T[i].say);
        T_CASE(T[i].what);
        printf("%-40s runway %5.0f high at %5.0f turns at %5.0f, %4.0f ft\n", T[i].what, o.len, o.high, o.turn, o.agl);
        T_ASSERT(o.high < o.len - 500.0); /* else this shows nothing */
        T_ASSERT(o.turn >= o.len && o.agl >= 400.0);
        T_ASSERT(o.turn < fmax(o.len, o.high) + 9000.0); /* and it does turn */
        sbx_sim_free(s);
    }
}

void suite_sbx_climbout(void)
{
    test_waits();
}
