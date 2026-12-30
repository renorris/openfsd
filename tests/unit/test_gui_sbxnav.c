/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation data as the sweatbox's window shows it (gui/sbxnav.h), and what an
 * aircraft would do after a command (gui/sbxtry.h): that has to be what the real
 * simulation then does. In the invented world of nav_world.h. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "fms_fly.h"
#include "gui/sbxnav.h"
#include "gui/sbxtry.h"
#include "nav_world.h"
#include "text/gui.h"
#include "suites.h"

static sbx_pt middle(void)
{
    sbx_pt p;
    p.lat = NAV_WORLD_LAT;
    p.lon = NAV_WORLD_LON;
    return p;
}

static void look(sbv_view *v, double nm_wide)
{
    memset(v, 0, sizeof *v);
    v->w = 1000.0f;
    v->h = 700.0f;
    v->ppf = 1000.0 / (nm_wide * SBV_FT_PER_NM);
}

static int has(const sbn_pt *const *p, size_t n, uint32_t pt)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i]->pt == pt)
            return 1;
    return 0;
}

/* ---- the map ---------------------------------------------------------------------------- */

/* The data is that of the whole world: what is far away is left out, wherever the map is, the poles and the date line included. */
static void test_whole_world(void)
{
    static const sbx_pt at[] = {{53.42, -6.27}, {-17.0, 179.5}, {89.0, 10.0}, {-88.0, -120.0}, {0.0, 0.0}, {-53.42, 173.73}};
    sbx_navb *b = sbx_navb_new();
    const sbx_nav *n = NULL;
    sbx_navb_cut cut;
    sbx_issues is;
    char err[200] = "", id[8];
    size_t i, j, k, all = 0;
    int la, lo, no = 0;
    T_ASSERT(b != NULL);
    sbx_navb_cycle(b, "2601", "2026-01-22", "2026-02-19", "invented");
    for (la = -88; la <= 88; la += 4)
        for (lo = -180; lo < 180; lo += 4) {
            sbx_nav_pt q;
            memset(&q, 0, sizeof q);
            snprintf(id, sizeof id, "%c%c%c%c%c", 'A' + no / 17576 % 26, 'A' + no / 676 % 26, 'A' + no / 26 % 26, 'A' + no % 26, 'X');
            no++;
            memcpy(q.id, id, sizeof q.id);
            memcpy(q.region, "XX", 3);
            q.kind = SBX_NV_VOR; /* those are there however wide the view is */
            q.pos.lat = la;
            q.pos.lon = lo;
            T_EQ_INT(sbx_navb_point(b, &q), 0);
        }
    memset(&cut, 0, sizeof cut);
    cut.icao = "";
    sbx_issues_init(&is);
    if (sbx_navb_make(b, &cut, &n, &is, TEXT_ENGLISH, err, sizeof err) != 0)
        t_fail(__FILE__, __LINE__, "no data: %s", err);
    sbx_issues_free(&is);
    sbx_navb_free(b);
    if (n == NULL)
        return;
    T_EQ_INT(sbx_nav_points(n), no);
    for (i = 0; i < sizeof at / sizeof at[0]; i++) {
        const sbn_pt *const *p;
        sbv_plane pl;
        sbv_view v;
        sbn *s;
        size_t around = 0;
        sbv_plane_at(&pl, at[i]);
        s = sbn_new(n, "", &pl);
        T_ASSERT(s != NULL);
        if (s == NULL)
            break;
        look(&v, 1.0); /* as wide as it gets, in a window larger than any: all of what it has */
        v.w = v.h = 3200.0f;
        v.ppf = SBV_PPF_MIN;
        k = sbn_points(s, &v, SBN_NAVAIDS, &p);
        T_ASSERT(k > 0);
        for (j = 0; j < k; j++) {
            const sbx_nav_pt *q = sbx_nav_point(n, p[j]->pt);
            sbv_xy is_at = sbv_to(&pl, q->pos);
            T_ASSERT(sbx_dist_nm(at[i], q->pos) <= SBN_NM * 1.01);
            T_ASSERT(hypot((double)p[j]->x - is_at.x, (double)p[j]->y - is_at.y) < 5.0);
        }
        look(&v, 600.0); /* and near its middle nothing is missing: they are far enough apart to be shown, but at a pole */
        k = sbn_points(s, &v, SBN_NAVAIDS, &p);
        for (j = 0; j < sbx_nav_points(n); j++) {
            const sbx_nav_pt *q = sbx_nav_point(n, (uint32_t)j);
            if (fabs(at[i].lat) > 80.0 || sbx_dist_nm(at[i], q->pos) > 200.0)
                continue;
            around++;
            T_ASSERT(has(p, k, (uint32_t)j));
        }
        T_ASSERT(around > 0 || fabs(at[i].lat) > 80.0);
        all += around;
        sbn_free(s);
    }
    T_ASSERT(all > 10u);
    sbx_nav_drop(n);
}

static void test_points(void)
{
    const sbx_nav *n = nav_world();
    sbv_plane pl;
    sbv_view v;
    sbn *s;
    const sbn_pt *const *p;
    const sbn_seg *const *g;
    uint32_t before[400];
    size_t i, j, k, nb;
    double nm;
    T_ASSERT(n != NULL);
    sbv_plane_at(&pl, middle());
    s = sbn_new(n, "XXDB", &pl);
    T_ASSERT(s != NULL && sbn_data(s) == n);
    T_ASSERT(hypot(sbv_to(&pl, middle()).x - sbv_to(sbn_plane(s), middle()).x, sbv_to(&pl, middle()).y - sbv_to(sbn_plane(s), middle()).y) < 0.01);
    look(&v, 200.0);
    T_EQ_INT(sbn_points(s, &v, 0, &p), 0); /* nothing that nobody asked for */
    T_ASSERT(sbn_points(s, &v, SBN_NAVAIDS, &p) > 0);
    for (i = 0, k = sbn_points(s, &v, SBN_NAVAIDS, &p); i < k; i++)
        T_ASSERT(p[i]->kind != SBX_NV_FIX);
    T_ASSERT(sbn_airways(s, &v, &g) > 0);
    for (nb = 0, nm = 400.0; nm > 5.0; nm /= 1.5) { /* coming closer */
        look(&v, nm);
        k = sbn_points(s, &v, SBN_FIXES | SBN_NAVAIDS, &p);
        for (i = 0; i < k; i++)
            for (j = 0; j < i; j++)
                T_ASSERT(hypot((double)(p[i]->x - p[j]->x), (double)(p[i]->y - p[j]->y)) * v.ppf >= SBN_APART - 0.01);
        for (i = 0; i < nb; i++) { /* what was there stays, unless it is out of the view now */
            const sbx_nav_pt *o = sbx_nav_point(n, before[i]);
            double x, y;
            sbv_screen(&v, sbv_to(&pl, o->pos), &x, &y);
            if (x > 0.0 && y > 0.0 && x < 1000.0 && y < 700.0)
                T_ASSERT(has(p, k, before[i]));
        }
        for (nb = 0; nb < k && nb < sizeof before / sizeof before[0]; nb++)
            before[nb] = p[nb]->pt;
    }
    look(&v, 60.0); /* moved by a little: the same ones */
    k = sbn_points(s, &v, SBN_FIXES, &p);
    for (nb = 0; nb < k && nb < sizeof before / sizeof before[0]; nb++)
        before[nb] = p[nb]->pt;
    v.cx += 7.0 / v.ppf;
    k = sbn_points(s, &v, SBN_FIXES, &p);
    for (i = 0; i < nb; i++) {
        double x, y;
        sbv_screen(&v, sbv_to(&pl, sbx_nav_point(n, before[i])->pos), &x, &y);
        if (x > 0.0 && y > 0.0 && x < 1000.0 && y < 700.0)
            T_ASSERT(has(p, k, before[i]));
    }
    if (k > 0) { /* and the one under the mouse */
        sbv_xy at;
        double x, y;
        const sbn_pt *q = p[0], *r;
        at.x = (double)q->x;
        at.y = (double)q->y;
        sbv_screen(&v, at, &x, &y);
        r = sbn_at(s, &v, x + 3.0, y - 3.0, 12.0);
        T_ASSERT(r != NULL && r->pt == q->pt);
        T_ASSERT(sbn_at(s, &v, x + 14.0, y, 12.0) != q);
    }
    sbn_free(s);
    sbx_nav_drop(n);
}

/* ---- procedures ------------------------------------------------------------------------------ */

static int in_procs(const sbn_proc *p, size_t n, const char *id)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (strcmp(p[i].id, id) == 0)
            return 1;
    return 0;
}

static void test_procs(void)
{
    const sbx_nav *n = nav_world();
    sbn_proc p[32];
    char rw[16][4], tr[16][8];
    sbn_final f[16];
    size_t i, k;
    k = sbn_procs(n, "XXDB", SBX_NP_SID, "28R", p, 32);
    T_ASSERT(in_procs(p, k, "LUMI1A") && !in_procs(p, k, "ROSD2C") && !in_procs(p, k, "OSTI1G"));
    k = sbn_procs(n, "XXDB", SBX_NP_SID, "16", p, 32);
    T_ASSERT(in_procs(p, k, "ROSD2C") && !in_procs(p, k, "LUMI1A"));
    k = sbn_procs(n, "XXDB", SBX_NP_SID, "", p, 32);
    T_EQ_INT(k, 8);
    k = sbn_procs(n, "XXDB", SBX_NP_STAR, "10L", p, 32);
    T_ASSERT(in_procs(p, k, "LUMI2R") && !in_procs(p, k, "ROSD1N"));
    k = sbn_procs(n, "XXDB", SBX_NP_APPROACH, "28L", p, 32);
    T_ASSERT(k == 3 && in_procs(p, k, "I28L") && in_procs(p, k, "R28LZ") && in_procs(p, k, "N28L"));
    T_EQ_STR(p[0].name, "ILS 28L"); /* the most exact one first */
    T_EQ_INT(sbn_procs(n, "XXXX", SBX_NP_SID, "", p, 32), 0);
    k = sbn_transitions(n, "XXDB", SBX_NP_APPROACH, "I28L", tr, 16);
    T_EQ_INT(k, 3);
    k = sbn_app_runways(n, "XXDB", rw, 16);
    T_ASSERT(k >= 6);
    for (i = 1; i < k; i++)
        T_ASSERT(rw[i][0] == '\0' || strcmp(rw[i - 1u], rw[i]) < 0);
    k = sbn_finals(n, "XXDB", 12.0, f, 16);
    T_ASSERT(k >= 6);
    for (i = 0; i < k; i++) {
        double d = sbx_dist_ft(f[i].from, f[i].to) / SBV_FT_PER_NM;
        T_ASSERT(fabs(d - 12.0) < 0.1);
    }
    sbx_nav_drop(n);
}

static void leg(v2_sbx_fms *f, const char *name, const char *via, int sec, unsigned flags)
{
    v2_sbx_leg *l = &f->leg[f->nleg++];
    memset(l, 0, sizeof *l);
    memcpy(l->name, name, strlen(name) + 1u);
    memcpy(l->via, via, strlen(via) + 1u);
    l->sec = (uint8_t)sec;
    l->flags = flags;
}

static void test_words(void)
{
    const sbx_nav *n = nav_world();
    static v2_sbx_fms f;
    char w[8][12], z[96];
    v2_sbx_leg l;
    sbn_chart c;
    sct_names names;
    sct_hint h;
    /* what a filed route has that nobody knows */
    T_EQ_INT(sbn_unknown(n, "N0450F350 LUMI1A LUMIX DCT TEVKA/N0430F370 X21 5330N00800W DCT XXDB/28L", "XXDB", "XXDB", NULL, w, 8), 0);
    T_EQ_INT(sbn_unknown(n, "LUMIX QQQQQ UZ999 QQQQQ TEVKA", "XXDB", "XXDB", NULL, w, 8), 2);
    T_EQ_STR(w[0], "QQQQQ");
    T_EQ_STR(w[1], "UZ999");
    memset(&f, 0, sizeof f);
    leg(&f, "QQQQQ", "UZ999", 0, 0);
    T_EQ_INT(sbn_unknown(n, "LUMIX QQQQQ UZ999 TEVKA", "XXDB", "XXDB", &f, w, 8), 0); /* it flies there all the same */
    memset(&f, 0, sizeof f);
    memcpy(f.arr, "XXZZ", 5);
    T_EQ_INT(sbn_unknown(n, "LUMIX XXZZ", "XXDB", "XXDB", &f, w, 8), 0);              /* where its plan leads, whatever was filed */
    T_EQ_INT(sbn_unknown(n, "LUMIX XXZZ", "XXDB", "XXDB", NULL, w, 8), 1);
    T_EQ_INT(sbn_unknown(NULL, "QQQQQ", "XXDB", "XXDB", NULL, w, 8), 0);              /* without data nothing is said */
    /* limits, as a chart writes them */
    memset(&l, 0, sizeof l);
    sbn_chart_of(&l, 5000, &c);
    T_ASSERT(c.n == 0 && c.spd[0] == '\0');
    l.alt = SBX_ALT_BETWEEN;
    l.alt1 = 13000;
    l.alt2 = 4000;
    l.spd = SBX_SPD_MOST;
    l.kt = 280;
    sbn_chart_of(&l, 5000, &c);
    T_EQ_INT(c.n, 2);
    T_EQ_STR(c.alt[0], "FL130");
    T_EQ_STR(c.alt[1], "4000");
    T_ASSERT(c.bar[0] == SBN_OVER && c.bar[1] == SBN_UNDER);
    T_ASSERT(strstr(c.spd, "280") != NULL);
    sbn_chart_of(&l, 18000, &c);
    T_EQ_STR(c.alt[0], "13000");
    l.spd = SBX_SPD_NONE;
    l.alt = SBX_ALT_AT;
    l.alt1 = 9960;
    sbn_chart_of(&l, 5000, &c);
    T_ASSERT(c.n == 1 && c.bar[0] == (SBN_OVER | SBN_UNDER) && c.spd[0] == '\0');
    T_EQ_STR(c.alt[0], "FL100");
    l.alt = SBX_ALT_ABOVE;
    sbn_chart_of(&l, 18000, &c);
    T_EQ_INT(c.bar[0], SBN_UNDER);
    l.alt = SBX_ALT_BELOW;
    sbn_chart_of(&l, 18000, &c);
    T_EQ_INT(c.bar[0], SBN_OVER);
    l.flags = V2_SBX_L_MAP; /* how high a threshold is: no limit */
    sbn_chart_of(&l, 18000, &c);
    T_EQ_INT(c.n, 0);
    /* the command line */
    memset(&names, 0, sizeof names);
    names.nav = n;
    names.mine = "";
    T_ASSERT(sbn_begins("dct ") && sbn_begins("hfix ") && sbn_begins("cfix ") && !sbn_begins("dct") && !sbn_begins("fh ") && !sbn_begins("dct lumix "));
    sct_complete("dct ", 4, &names, &h);
    T_EQ_INT(sbn_wants(&h), SBN_FIX);
    T_ASSERT(sbn_shows(&h));
    T_EQ_INT(sbn_fill("dct ", &h, "LUMIX", z, sizeof z), 0);
    T_EQ_STR(z, "dct lumix ");
    T_EQ_INT(sbn_fill("dct ", &h, "LUMIX", z, 8), -1);
    sct_complete("fh ", 3, &names, &h);
    T_EQ_INT(sbn_wants(&h), SBN_NO);
    sbx_nav_drop(n);
}

/* ---- before it is given --------------------------------------------------------------------- */

/* The records of an aircraft, as the server makes them. */
static void records(const sbx_sim *s, uint32_t id, v2_sbx_aircraft *o, v2_sbx_fms *f, sbx_fms *w)
{
    const sbx_ac *a = sbx_sim_get(s, id);
    memset(o, 0, sizeof *o);
    memset(f, 0, sizeof *f);
    snprintf(o->callsign, sizeof o->callsign, "%s", a->callsign);
    snprintf(o->type, sizeof o->type, "%s", a->type);
    snprintf(o->dep, sizeof o->dep, "%s", a->dep);
    snprintf(o->arr, sizeof o->arr, "%s", a->arr);
    snprintf(o->route, sizeof o->route, "%.*s", (int)sizeof o->route - 1, a->route);
    o->engine = (uint8_t)a->engine;
    o->cruise_ft = (uint32_t)a->cruise_ft;
    o->lat_e7 = (int32_t)lround(a->pos.lat * 1e7);
    o->lon_e7 = (int32_t)lround(a->pos.lon * 1e7);
    o->alt_ft = (int32_t)lround(a->alt_ft);
    o->vs_fpm = (int32_t)lround(a->vs_fpm);
    o->gs_kt = (uint32_t)lround(a->gs_kt);
    o->ias_kt = a->on_ground ? 0 : (uint32_t)lround(a->ias_kt);
    o->hdg = (uint32_t)lround(sbx_norm360(a->hdg - NAV_WORLD_VAR)) % 360u; /* magnetic */
    o->motion = 1;
    o->vn = (int32_t)lround(a->gs_kt * 51.4444 * cos(a->track * 0.017453292519943));
    o->ve = (int32_t)lround(a->gs_kt * 51.4444 * sin(a->track * 0.017453292519943));
    o->hdg16 = (uint32_t)lround(sbx_norm360(a->hdg) * 65536.0 / 360.0) & 0xffffu;
    o->alt_cm = (int32_t)lround(a->alt_ft * 30.48);
    o->on_ground = a->on_ground != 0;
    o->want_hdg = a->want_hdg < 0 ? -1 : (int32_t)lround(a->want_hdg);
    o->lnav = (uint8_t)a->lnav;
    o->vnav = (uint8_t)a->vnav;
    o->app_cleared = (uint8_t)a->app_cleared;
    o->missed = a->missed != 0;
    o->want_alt = a->want_alt < 0 ? -1 : (int32_t)lround(a->want_alt);
    if (sbx_sim_fms(s, id, w)) {
        sbt_plan(w, f);
        o->fms = w->no;
    }
}

/* How far a line is from another one at most, miles, over the first so many miles of it. */
static double apart(const sbx_fms *a, const sbx_fms *b, double nm)
{
    sbv_plane pl;
    double most = 0.0, gone = 0.0;
    size_t i, j;
    sbv_plane_at(&pl, middle());
    for (i = 0; i < a->npt && gone < nm; i++) {
        double least = 1e18;
        gone += i > 0 ? sbx_dist_ft(a->pt[i - 1u], a->pt[i]) / SBV_FT_PER_NM : 0.0;
        for (j = 1; j < b->npt; j++) {
            double u;
            least = fmin(least, sbv_dist(sbv_to(&pl, a->pt[i]), sbv_to(&pl, b->pt[j - 1u]), sbv_to(&pl, b->pt[j]), &u));
        }
        most = fmax(most, least);
    }
    return most / SBV_FT_PER_NM;
}

static size_t to_come(const sbx_fms *w, const sbx_fms_leg **out, size_t cap)
{
    size_t i, k = 0;
    for (i = 0; i < w->nleg && k < cap; i++)
        if (!(w->leg[i].flags & SBX_FL_DONE))
            out[k++] = &w->leg[i];
    return k;
}

static void test_try(void)
{
    /* what it was told before, for how long it flew then, and what is tried */
    static const struct {
        const char *before[6];
        double secs;
        const char *line;
    } C[] = {
        {{"rte lumix x21 tevka"}, 60, "dct tevka"},
        {{"star lumi2r.lumix 28l", "expect i28l nolda"}, 200, "dct db502"},
        {{"star lumi2r.lumix 28l", "expect i28l nolda"}, 200, "app i28l nolda"},
        {{"star lumi2r.lumix 28l", "expect i28l nolda"}, 200, "dct db442"},
        {{"star lumi2r.lumix 28l", "expect i28l nolda"}, 200, "hfix db503"},
        {{"star lumi2r.lumix 28l", "app i28l nolda"}, 400, "app i28r"},
        {{"star lumi2r.lumix 28l", "expect i28l nolda", "fh 150"}, 200, "rejoin"},
        {{"star lumi2r.lumix 28l", "expect i28l nolda", "fh 150"}, 30, "dct gerpa"},
        {{"star lumi2r.lumix 28l", "expect i28l nolda", "dct db503", "hfix db702", "dct db442"}, 60, "dct db402"},
        {{"star lumi2r.lumix 28l", "expect i28l nolda", "dct db503", "hfix db702", "dct db442"}, 60, "app i28l nolda"},
        {{"star lumi2r.lumix 28l"}, 100, "rte tevka"},
        {{NULL}, 0, "star lumi2r.lumix 28l"},
    };
    static sbx_fms real, tried, now;
    static v2_sbx_fms f;
    v2_sbx_aircraft a;
    char why[200];
    size_t i, k;
    sbt *t = sbt_new();
    sbx_apt apt;
    const sbx_nav *n = nav_world();
    T_ASSERT(t != NULL && n != NULL);
    T_EQ_INT(nav_world_apt(&apt), 0);
    memset(&a, 0, sizeof a);
    T_EQ_INT(sbt_try(t, &a, NULL, "dct lumix", &tried, why, sizeof why), -1); /* nothing to try it with */
    sbt_world(t, &apt, n);
    for (i = 0; i < 2u * (sizeof C / sizeof C[0]); i++) { /* in calm air, and in a wind that the window works out from the records */
        const size_t j = i % (sizeof C / sizeof C[0]);
        sbx_sim *s = fly_world();
        ac *c;
        uint32_t id;
        const sbx_fms_leg *x[SBX_FMS_LEGS], *y[SBX_FMS_LEGS];
        size_t nx, ny, m;
        double d;
        int is;
        if (i != j)
            OK(0, "wind 200/60");
        c = fly_ac(s, "A320", fly_pt(s, "LUMIX").pos, 11000, 100, 280);
        id = c->pub.id;
        for (k = 0; k < 6 && C[j].before[k] != NULL; k++)
            OK(id, C[j].before[k]);
        play_run(s, C[j].secs);
        records(s, id, &a, &f, &now);
        is = sbt_try(t, &a, a.fms != 0 ? &f : NULL, C[j].line, &tried, why, sizeof why);
        T_EQ_INT(is, 1);
        if (is != 1)
            t_fail(__FILE__, __LINE__, "\"%s\" cannot be tried: %s", C[j].line, why);
        OK(id, C[j].line);
        T_ASSERT(sbx_sim_fms(s, id, &real));
        nx = to_come(&real, x, SBX_FMS_LEGS);
        ny = to_come(&tried, y, SBX_FMS_LEGS);
        t_checks++;
        if (nx != ny)
            t_fail(__FILE__, __LINE__, "\"%s\": %u legs, tried %u", C[j].line, (unsigned)nx, (unsigned)ny);
        for (m = 0; m < nx && m < ny; m++) {
            t_checks++;
            if (strcmp(x[m]->name, y[m]->name) != 0 || x[m]->sec != y[m]->sec)
                t_fail(__FILE__, __LINE__, "\"%s\", leg %u: %s (%d), tried %s (%d)", C[j].line, (unsigned)m, x[m]->name, x[m]->sec, y[m]->name,
                       y[m]->sec);
        }
        d = apart(&real, &tried, 60.0);
        t_checks++;
        if (d > 0.5) /* a line of 20 miles across is then a pixel or two */
            t_fail(__FILE__, __LINE__, "\"%s\"%s: the line is %.2f NM beside what was shown", C[j].line, i != j ? " in the wind" : "", d);
        sbx_sim_free(s);
    }
    { /* what cannot be done says why, and nothing changes the real one */
        sbx_sim *s = fly_world();
        ac *c = fly_ac(s, "A320", fly_pt(s, "LUMIX").pos, 11000, 100, 280);
        records(s, c->pub.id, &a, &f, &now);
        T_EQ_INT(sbt_try(t, &a, NULL, "dct qqqqq", &tried, why, sizeof why), 0);
        T_ASSERT(why[0] != '\0');
        T_EQ_INT(sbt_try(t, &a, NULL, "rejoin", &tried, why, sizeof why), 0);
        T_EQ_INT(sbx_sim_get(s, c->pub.id)->fms, 0);
        sbx_sim_free(s);
    }
    sbt_free(t);
    sbx_apt_free(&apt);
    sbx_nav_drop(n);
}

/* Aircraft on a route before they are added: who comes, and where, is what the session does with the same line. */
static void test_adds(void)
{
    static const char *const LINE[] = {"add rte sokra ux14 lumix lumi2r xxdb", "add lumix-20 rte sokra ux14 lumix lumi2r xxdb",
                                       "arrivals lumix 3 10 rte sokra ux14 lumix lumi2r xxdb", "add 40% rte xxdk kugan x7 cav xdb ostim xxfa",
                                       "add i h j lumix+3 23000 rte sokra ux14 lumix lumi2r xxdb",
                                       "add 40% rte xxdk kugan x7 cav xdb ostim xxfa"};
    static sbt_adds o;
    static v2_sbx_aircraft had[8];
    static v2_sbx_fms f;
    static sbx_fms w;
    size_t i, k, n = 0;
    sbt *t = sbt_new();
    sbx_apt apt;
    const sbx_nav *nav = nav_world();
    sbx_sim *s = fly_world();
    T_ASSERT(t != NULL && nav != NULL && s != NULL);
    T_EQ_INT(nav_world_apt(&apt), 0);
    T_EQ_INT(sbt_add(t, had, 0, LINE[0], &o), -1); /* nothing to try it with */
    sbt_world(t, &apt, nav);
    for (i = 0; i < sizeof LINE / sizeof LINE[0]; i++) {
        char line[SBX_LINE_MAX + 2], as[200] = "";
        const char *rte = strstr(LINE[i], " rte ");
        T_EQ_INT(sbt_add(t, had, n, LINE[i], &o), 1);
        T_EQ_INT(o.n, i == 2 ? 3 : 1);
        T_ASSERT(o.fms.nleg > 0 && o.way.n > 2 && o.way.at >= o.way.least - 0.1 && o.way.at <= o.way.most + 0.1);
        T_ASSERT(strstr(o.note, "Aircraft added") == NULL);
        for (k = 0; k < o.n; k++)
            snprintf(as + strlen(as), sizeof as - strlen(as), "%s%s/%s", k > 0 ? "," : "", o.ac[k].callsign, o.ac[k].type);
        snprintf(line, sizeof line, "%.*s as %s%s", (int)(rte - LINE[i]), LINE[i], as, rte);
        T_EQ_INT(sbx_sim_command(s, 0, line, NULL, NULL), 0);
        T_EQ_INT(sbx_sim_count(s), n + o.n);
        for (k = 0; k < o.n && n < 8; k++, n++) {
            const sbx_ac *c = sbx_sim_find(s, o.ac[k].callsign);
            T_ASSERT(c != NULL);
            if (c == NULL)
                continue;
            T_EQ_STR(c->type, o.ac[k].type);
            t_checks++;
            if (sbx_dist_nm(c->pos, o.ac[k].pos) > 0.05 || fabs(c->alt_ft - o.ac[k].alt_ft) > 20.0 || fabs(sbx_angle(c->hdg, o.ac[k].hdg)) > 0.5)
                t_fail(__FILE__, __LINE__, "\"%s\": %s is %.2f NM and %.0f ft from where it was shown, %s", line, c->callsign, sbx_dist_nm(c->pos, o.ac[k].pos),
                       c->alt_ft - o.ac[k].alt_ft, o.note);
            records(s, c->id, &had[n], &f, &w);
        }
    }
    T_EQ_INT(sbt_add(t, had, n, "add rte qqqqq rrrrr", &o), 0);
    T_ASSERT(strstr(o.note, "QQQQQ") != NULL && o.n == 0);
    T_EQ_INT(sbt_add(t, had, n, "add lumix-20 rte sokra qqqqq lumix lumi2r xxdb", &o), 1);
    T_ASSERT(strstr(o.note, "QQQQQ") != NULL);
    sbx_sim_free(s);
    sbt_free(t);
    sbx_apt_free(&apt);
    sbx_nav_drop(nav);
}

/* Whatever was done to a plan before: what is shown before the next command is what happens then. Commands by chance, with time
 * between them; each time the aircraft that is told, and a copy of it made of its records alone. */
static uint32_t dice(uint32_t *at, uint32_t n)
{
    *at = *at * 1664525u + 1013904223u;
    return (*at >> 12) % n;
}

static void any_line(uint32_t *at, char *z, size_t cap)
{
    static const char *const FIX[] = {"lumix", "tevka", "db501", "db502", "db503", "db442", "db402", "db702", "gerpa", "nolda", "ci28l", "rosdi", "banor", "xdb"};
    static const char *const LINE[] = {"star lumi2r.lumix 28l", "star lumi2r 28l", "star bano2k", "star rosd1n 28l", "rte lumix x21 tevka", "rte lumix db442", "expect i28l nolda",
                                       "expect i28r", "app i28l", "app i28l nolda", "app r28lz gerpa", "app h16", "app d34", "rejoin", "rejoin", "asfiled", "xhold",
                                       "missed", "dvia", "capp", "hhere", "expect i28l vectors", "app i16 vectors", "expect 10l", "star lumi2r"};
    static const char *const ONE[] = {"dct ", "dct ", "dct ", "dct . only", "hfix ", "hfix . l", "skipfix ", "cfix . 6000", "rejoin ", "then ", "then ", "depart . 180"}; /* .: the fix, else it is the last word */
    uint32_t k = dice(at, 10);
    const char *a = FIX[dice(at, sizeof FIX / sizeof FIX[0])], *b = FIX[dice(at, sizeof FIX / sizeof FIX[0])];
    if (k < 4u)
        snprintf(z, cap, "%s", LINE[dice(at, sizeof LINE / sizeof LINE[0])]);
    else if (k < 8u) {
        const char *o = ONE[dice(at, sizeof ONE / sizeof ONE[0])];
        size_t w = strcspn(o, ".");
        snprintf(z, cap, "%.*s%s%s", (int)w, o, a, o[w] != '\0' ? o + w + 1u : "");
    }
    else if (k == 8u)
        snprintf(z, cap, "dct %s then %s", a, b);
    else if (dice(at, 2))
        snprintf(z, cap, "fh %u", 10u * (1u + dice(at, 36)));
    else
        snprintf(z, cap, "int %s %u", a, 10u * (1u + dice(at, 36)));
}

static void test_try_any(void)
{
    static sbx_fms real, tried, now;
    static v2_sbx_fms f;
    sbt *t = sbt_new();
    sbx_apt apt;
    const sbx_nav *n = nav_world();
    uint32_t seed, last = 400, same = 0, other = 0;
    const char *one = getenv("OPENFSD_TEST_SEED"), *many = getenv("OPENFSD_TEST_SEEDS");
    uint64_t v;
    T_ASSERT(t != NULL && n != NULL);
    T_EQ_INT(nav_world_apt(&apt), 0);
    sbt_world(t, &apt, n);
    if (many != NULL && slice_to_u64(slice_cstr(many), 10, &v) == 0)
        last = (uint32_t)v;
    for (seed = 1; seed <= last; seed++) {
        uint32_t at = seed * 7919u, k, m;
        sbx_sim *s;
        ac *c;
        uint32_t id;
        char z[80], why[300], had[600] = "";
        const sbx_fms_leg *x[SBX_FMS_LEGS], *y[SBX_FMS_LEGS];
        size_t nx, ny, i, bad;
        double d;
        v2_sbx_aircraft a;
        int is, did;
        if (one != NULL && slice_to_u64(slice_cstr(one), 10, &v) == 0 && v != seed)
            continue;
        s = fly_world();
        { /* one after the other: a compiler may work out the arguments of a call in any order */
            sbx_pt from = fly_pt(s, dice(&at, 2) ? "LUMIX" : "BANOR").pos;
            double alt = 6000 + 1000 * (double)dice(&at, 8), hdg = 10 * (double)dice(&at, 36);
            c = fly_ac(s, "A320", from, alt, hdg, 240);
        }
        id = c->pub.id;
        m = 1u + dice(&at, 6);
        for (k = 0; k < m; k++) {
            any_line(&at, z, sizeof z);
            is = sbx_sim_command(s, id, z, NULL, NULL);
            snprintf(had + strlen(had), sizeof had - strlen(had), "%s%s; ", is == 0 ? "" : "(no) ", z);
            play_run(s, dice(&at, 3) ? dice(&at, 40) : dice(&at, 400));
        }
        if (sbx_sim_get(s, id) == NULL) { /* it has landed, or left */
            sbx_sim_free(s);
            continue;
        }
        any_line(&at, z, sizeof z);
        records(s, id, &a, &f, &now);
        is = sbt_try(t, &a, a.fms != 0 ? &f : NULL, z, &tried, why, sizeof why);
        did = sbx_sim_command(s, id, z, NULL, NULL) == 0;
        sbx_sim_look(s, id);
        did = did && sbx_sim_fms(s, id, &real);
        bad = (size_t)(is != did);
        d = 0.0;
        nx = ny = 0;
        if (is == 1 && did) {
            nx = to_come(&real, x, SBX_FMS_LEGS);
            ny = to_come(&tried, y, SBX_FMS_LEGS);
            bad += nx != ny;
            for (i = 0; i < nx && i < ny; i++)
                bad += strcmp(x[i]->name, y[i]->name) != 0 || x[i]->sec != y[i]->sec;
            d = apart(&real, &tried, 60.0);
        }
        if (bad == 0 && d <= 0.5)
            same++;
        else {
            other++;
            if (many != NULL || one != NULL) {
                fprintf(stderr, "seed %u: %s| %s: %d %d, %u and %u legs, %u other, %.2f NM. st %d lnav %d %s\n", seed, had, z, is, did, (unsigned)nx, (unsigned)ny, (unsigned)bad, d, a.st, a.lnav, why);
                for (i = 0; one != NULL && i < f.nleg; i++)
                    fprintf(stderr, "  %-8s %-7s %u %5x crs %d turn %c\n", f.leg[i].name, f.leg[i].via, f.leg[i].sec, f.leg[i].flags, f.leg[i].crs, f.leg[i].turn ? f.leg[i].turn : '-');
                for (i = 0; one != NULL && (i < nx || i < ny); i++)
                    fprintf(stderr, "    real %-8s tried %-8s\n", i < nx ? x[i]->name : "", i < ny ? y[i]->name : "");
            }
        }
        sbx_sim_free(s);
    }
    t_checks++;
    if (many != NULL)
        fprintf(stderr, "%u the same, %u other\n", same, other);
    if (other * 100u > (same + other) * 3u) /* in a hold, say, the records do not have which side of it the aircraft is on */
        t_fail(__FILE__, __LINE__, "%u of %u previews were not what happened: OPENFSD_TEST_SEEDS=%u shows them", other, same + other, last);
    sbt_free(t);
    sbx_apt_free(&apt);
    sbx_nav_drop(n);
}

/* ---- a whole continent ------------------------------------------------------------------------- */

static double ms_since(clock_t t) { return (double)(clock() - t) * 1000.0 / CLOCKS_PER_SEC; }

static void name_of(unsigned i, char out[6])
{
    int k;
    for (k = 4; k >= 0; k--, i /= 26u)
        out[k] = (char)('A' + (int)(i % 26u));
    out[5] = '\0';
}

/* 20,000 points and 20,000 parts of procedures: a view must cost next to nothing. The bounds are wide, for slow machines and
 * sanitizers; OPENFSD_TEST_TIMES=1 prints what it took. */
static void test_many(void)
{
    enum { POINTS = 20000, AIRPORTS = 200, EACH = 100 };
    sbx_navb *b = sbx_navb_new();
    const sbx_nav *n = NULL;
    sbx_navb_cut cut;
    sbx_issues is;
    char err[200] = "";
    sbv_plane pl;
    sbv_view v;
    sbn *s;
    const sbn_pt *const *p;
    const sbn_seg *const *g;
    static sbn_proc procs[256];
    sct_names names;
    sct_hint h;
    clock_t t;
    double index, frame = 0.0, complete, list;
    unsigned i, k;
    size_t most = 0, routes = 0;
    T_ASSERT(b != NULL);
    sbx_navb_cycle(b, "2601", "2026-01-22", "2026-02-19", "invented");
    for (i = 0; i < POINTS; i++) {
        sbx_nav_pt q;
        memset(&q, 0, sizeof q);
        name_of(i * 7u + 1000u, q.id);
        memcpy(q.region, "XX", 3);
        q.kind = SBX_NV_FIX;
        q.pos.lat = NAV_WORLD_LAT + ((double)(i % 141u) - 70.0) * 0.09;
        q.pos.lon = NAV_WORLD_LON + ((double)(i / 141u) - 71.0) * 0.14;
        T_EQ_INT(sbx_navb_point(b, &q), 0);
    }
    for (i = 0; i < AIRPORTS; i++) {
        sbx_nav_pt q;
        memset(&q, 0, sizeof q);
        name_of(i, q.id);
        q.id[0] = 'X';
        memmove(q.id + 1, q.id + 2, 4);
        memcpy(q.region, "XX", 3);
        q.kind = SBX_NV_AIRPORT;
        q.pos.lat = NAV_WORLD_LAT + ((double)(i % 14u) - 7.0) * 0.8;
        q.pos.lon = NAV_WORLD_LON + ((double)(i / 14u) - 7.0) * 1.3;
        T_EQ_INT(sbx_navb_point(b, &q), 0);
        for (k = 0; k < EACH; k++) {
            sbx_navb_leg l[3];
            char id[8];
            unsigned j;
            memset(l, 0, sizeof l);
            for (j = 0; j < 3; j++) {
                l[j].leg.term = (unsigned char)(j == 0 ? SBX_PT_IF : SBX_PT_TF);
                l[j].leg.theta = l[j].leg.rho = l[j].leg.course = l[j].leg.dist = -1.0f;
                name_of(((i * 97u + k * 13u + j) % POINTS) * 7u + 1000u, l[j].fix.id);
                memcpy(l[j].fix.region, "XX", 3);
            }
            snprintf(id, sizeof id, "P%03uA", k);
            T_EQ_INT(sbx_navb_route(b, q.id, SBX_NP_STAR, id, SBX_NR_COMMON, "", "", 0, l, 3), 0);
        }
    }
    memset(&cut, 0, sizeof cut);
    cut.icao = "XAAA";
    sbx_issues_init(&is);
    if (sbx_navb_make(b, &cut, &n, &is, TEXT_ENGLISH, err, sizeof err) != 0)
        t_fail(__FILE__, __LINE__, "no data: %s", err);
    sbx_issues_free(&is);
    sbx_navb_free(b);
    if (n == NULL)
        return;
    for (i = 0; i < AIRPORTS; i++) {
        const sbx_nav_route *r;
        char id[6];
        name_of(i, id);
        id[0] = 'X';
        memmove(id + 1, id + 2, 4);
        routes += sbx_nav_routes(n, id, &r);
    }
    T_ASSERT(routes > 10000u && sbx_nav_points(n) > 15000u);
    sbv_plane_at(&pl, middle());
    t = clock();
    s = sbn_new(n, "XAAA", &pl);
    index = ms_since(t);
    T_ASSERT(s != NULL);
    for (i = 0; i < 200u; i++) { /* from the whole of it to one airport, moving */
        double was;
        look(&v, 1200.0 / pow(1.02, (double)i));
        v.cx = (double)(i % 10u) * 9000.0;
        t = clock();
        most = sbn_points(s, &v, SBN_FIXES | SBN_NAVAIDS, &p) > most ? sbn_points(s, &v, SBN_FIXES | SBN_NAVAIDS, &p) : most;
        (void)sbn_airways(s, &v, &g);
        was = ms_since(t);
        frame = was > frame ? was : frame;
    }
    memset(&names, 0, sizeof names);
    names.nav = n;
    names.mine = "";
    t = clock();
    for (i = 0; i < 50u; i++)
        sct_complete("dct a", 5, &names, &h);
    complete = ms_since(t) / 50.0;
    t = clock();
    for (i = 0; i < 50u; i++)
        (void)sbn_procs(n, "XAAA", SBX_NP_STAR, "", procs, 256);
    list = ms_since(t) / 50.0;
    if (getenv("OPENFSD_TEST_TIMES") != NULL)
        printf("sbxnav: %u points, %u routes: index %.2f ms, a view %.3f ms at most (%u points), completion %.3f ms, procedures %.3f ms\n",
               (unsigned)sbx_nav_points(n), (unsigned)routes, index, frame, (unsigned)most, complete, list);
    T_ASSERT(index < 2000.0 && frame < 100.0 && complete < 100.0 && list < 100.0);
    T_ASSERT(most > 50u && most < 2000u);
    sbn_free(s);
    sbx_nav_drop(n);
}

/* A flight as the map draws it: which piece of the line belongs to which leg. */
static void test_course(void)
{
    /* east, a rounded corner, north, a hold at the end that comes back over its fix twice */
    sbv_xy line[] = {{0, 0}, {900, 0}, {960, 20}, {1000, 80}, {1000, 1000}, {1100, 1100}, {1200, 1000}, {1200, 500}, {1100, 400}, {1000, 500}, {1000, 1000}},
           fix[] = {{500, 0}, {1000, 0}, {1000, 600}, {1000, 1000}, {5000, 5000}, {1000, 1000}}, p;
    sbv_xy other[] = {{0, 400}, {1000, 500}, {1000, 1000}, {1100, 1100}, {1200, 1000}, {1200, 500}, {1100, 400}, {1000, 500}, {1000, 1000}}, cut[8];
    const size_t n = sizeof line / sizeof line[0], m = sizeof other / sizeof other[0];
    static const sbv_xy longer[] = {{0, 0}, {1000, 0}, {2000, 0}, {2500, 500}, {2500, 1500}},
                        around[] = {{0, 0}, {600, 0}, {700, 300}, {900, 300}, {1000, 0}, {2000, 0}}, back[] = {{900, 0}, {100, 0}}, across[] = {{500, -400}, {520, 400}};
    double end[6];
    sbn_span span[4];
    size_t k;
    sbn_ends(line, n, fix, 6, 200.0, end);
    T_ASSERT(fabs(end[0] - 500.0 / 900.0) < 1e-6);
    T_ASSERT(end[1] >= 1.0 && end[1] <= 3.0);              /* at the corner, though the line cuts it */
    T_ASSERT(end[2] > 3.0 && end[2] < 4.0);
    T_ASSERT(fabs(end[3] - 4.0) < 1e-6 || end[3] >= 4.0);  /* before the hold, */
    T_ASSERT(end[4] < 0.0);                                /* nowhere near the line, */
    T_ASSERT(end[5] >= end[3]);                            /* and never backwards */
    { /* a corner that is cut by more than that: passed where the line is nearest, as it goes on to the next one; else not */
        static const sbv_xy cut_line[] = {{0, 0}, {2000, 0}, {2400, 400}, {2400, 3000}}, on_it[] = {{3000, 0}, {2400, 2500}}, off_it[] = {{2400, 2500}, {3000, 3400}};
        double e[2];
        sbn_ends(cut_line, 4, on_it, 2, 200.0, e);
        T_ASSERT(e[0] < 0.0 && e[1] > 2.0); /* 707 of them: too far */
        sbn_ends(cut_line, 4, on_it, 2, 300.0, e);
        T_ASSERT(e[0] > 1.0 && e[0] < 2.2 && e[1] > 2.0);
        sbn_ends(cut_line, 4, off_it, 2, 300.0, e);
        T_ASSERT(e[0] > 2.0 && e[1] < 0.0); /* nothing comes after it */
    }
    { /* a hold: over its fix, round, and over it again; then on. And a way that does not come back */
        static const sbv_xy round[] = {{0, 0}, {5000, 0}, {5000, 2000}, {1000, 2000}, {1000, 0}, {5000, 0}, {9000, 0}};
        static const sbv_xy at = {5000, 0}, passed = {9000, 0};
        T_ASSERT(fabs(sbn_round(round, 7, 1.0, 6.0, at, 200.0) - 5.0) < 1e-9);
        T_ASSERT(sbn_round(round, 7, 5.0, 6.0, at, 200.0) == 5.0 && sbn_round(round, 7, 6.0, 6.0, passed, 200.0) == 6.0);
        T_ASSERT(sbn_round(round, 7, 1.0, 3.0, at, 200.0) == 1.0 && sbn_round(round, 0, 0.0, 6.0, at, 200.0) == 0.0);
    }
    sbn_ends(line, 1, fix, 6, 200.0, end);
    T_ASSERT(end[0] < 0.0 && end[5] < 0.0);
    p = sbn_on(line, n, 0.5);
    T_ASSERT(fabs(p.x - 450.0) < 1e-9 && p.y == 0.0);
    p = sbn_on(line, n, 1e9);
    T_ASSERT(p.x == 1000.0 && p.y == 1000.0);
    k = sbn_cut(line, n, 0.5, 3.5, cut, 8);
    T_ASSERT(k == 5u && fabs(cut[0].x - 450.0) < 1e-9 && fabs(cut[4].y - 540.0) < 1e-9);
    T_EQ_INT(sbn_cut(line, n, 0.5, 9.5, cut, 4), 4); /* no more than there is room for, and its end is there */
    T_ASSERT(cut[3].y > 700.0);
    T_EQ_INT(sbn_cut(line, n, 3.0, 3.0, cut, 8), 0);
    p = sbn_on(line, n, sbn_ahead(line, n, 0.0, 450.0));
    T_ASSERT(fabs(p.x - 450.0) < 1e-6 && fabs(p.y) < 1e-6);
    T_ASSERT(sbn_ahead(line, n, 0.5, 1e9) == (double)(n - 1u));
    { /* the top of descent, on the way to the first leg's end or behind it: 60, 90 and 100 tenths of a mile a leg */
        static v2_sbx_fms f;
        v2_sbx_aircraft a;
        static const sbv_xy path[] = {{0, 0}, {6000, 0}, {15000, 0}, {25000, 0}};
        const double to[] = {1.0, 2.0, 3.0}, gone[] = {1.0, -1.0, -1.0};
        memset(&f, 0, sizeof f);
        memset(&a, 0, sizeof a);
        f.nleg = 3;
        f.leg[1].nm10 = 90;
        f.leg[2].nm10 = 100;
        a.next_nm10 = 60;
        a.tod_nm10 = 30;
        T_ASSERT(fabs(sbn_on(path, 4, sbn_top(&a, &f, path, 4, to, 0.0)).x - 3000.0) < 1e-6);
        a.tod_nm10 = 105;
        T_ASSERT(fabs(sbn_on(path, 4, sbn_top(&a, &f, path, 4, to, 0.0)).x - 10500.0) < 1e-6);
        T_ASSERT(sbn_top(&a, &f, path, 4, gone, 0.0) < 0.0); /* the line does not lead there */
        a.next_nm10 = 30; /* half way to the first */
        a.tod_nm10 = 75;
        T_ASSERT(fabs(sbn_on(path, 4, sbn_top(&a, &f, path, 4, to, 0.5)).x - 10500.0) < 1e-6);
        a.tod_nm10 = 900; /* behind the end of its plan */
        T_ASSERT(sbn_top(&a, &f, path, 4, to, 0.5) < 0.0);
        a.tod_nm10 = -5; /* past it */
        T_ASSERT(sbn_top(&a, &f, path, 4, to, 0.5) < 0.0);
        a.tod_nm10 = 0;
        T_ASSERT(sbn_top(&a, &f, path, 4, to, 0.5) < 0.0);
        a.tod_nm10 = 30;
        a.fms_leg = -1;
        T_ASSERT(sbn_top(&a, &f, path, 4, to, 0.5) < 0.0);
    }
    /* another way that comes to the same line: from where on it is that */
    k = sbn_same(other, m, line, n, 5.0, span, 4);
    T_EQ_INT((int)k, 1);
    p = sbn_on(other, m, span[0].from);
    T_ASSERT(span[0].from < 1.2 && span[0].from > 0.7 && fabs(p.x - 1000.0) < 60.0 && fabs(p.y - 500.0) < 60.0);
    T_ASSERT(span[0].to == (double)(m - 1u) && sbn_in(span, k, 3.0) && !sbn_in(span, k, 0.5));
    T_EQ_INT((int)sbn_same(line, n, line, n, 5.0, span, 4), 1); /* all of it */
    T_ASSERT(span[0].from == 0.0 && span[0].to == (double)(n - 1u));
    /* it goes on where the other ends (an approach behind an arrival), and leaves it for a while in the middle */
    T_EQ_INT((int)sbn_same(longer, 5, longer, 3, 5.0, span, 4), 1);
    T_ASSERT(span[0].from == 0.0 && fabs(span[0].to - 2.0) < 0.05);
    T_EQ_INT((int)sbn_same(around, 6, longer, 3, 5.0, span, 4), 2);
    T_ASSERT(fabs(span[0].to - 1.0) < 0.05 && fabs(span[1].from - 4.0) < 0.05 && span[1].to == 5.0);
    /* back along the same line is another way, and so is a line that only crosses it */
    T_EQ_INT((int)sbn_same(back, 2, longer, 2, 5.0, span, 4), 0);
    T_EQ_INT((int)sbn_same(across, 2, longer, 3, 5.0, span, 4), 0);
    T_EQ_INT((int)sbn_same(line, 1, line, n, 5.0, span, 4), 0);
}

/* An approach over 11 miles to the runway, then a missed approach: which of them the line is. */
static void test_around(void)
{
    static v2_sbx_fms f;
    const double nm = SBV_FT_PER_NM;
    static const double at[6][2] = {{16, -6}, {11, -1.5}, {0.4, -0.5}, {-9.4, 0.4}, {-10.7, 4.9}, {-1.6, 4.2}};
    sbv_xy fix[6], line[6];
    size_t i;
    memset(&f, 0, sizeof f);
    f.nleg = 6;
    for (i = 0; i < 6u; i++) {
        fix[i].x = at[i][0] * nm;
        fix[i].y = at[i][1] * nm;
        f.leg[i].sec = i < 3u ? 3 : 4;
    }
    line[0].x = 13.0 * nm;
    line[0].y = -3.0 * nm;
    for (i = 1; i < 6u; i++)
        line[i] = fix[i];
    T_ASSERT(!sbn_goes_around(&f, line, 3, fix));  /* it lands */
    T_ASSERT(sbn_goes_around(&f, line, 6, fix));   /* the runway comes first, but it does not end there */
    T_ASSERT(sbn_goes_around(&f, line, 5, fix));   /* also when nothing leads on from the middle of it */
    line[3].x = -1.0 * nm;
    line[3].y = 1.0 * nm;
    T_ASSERT(!sbn_goes_around(&f, line, 4, fix));  /* circling to the other runway */
    line[3].x = 0.4 * nm;
    line[3].y = -20.0 * nm;
    T_ASSERT(!sbn_goes_around(&f, line, 4, fix));  /* somewhere else */
    T_ASSERT(!sbn_goes_around(&f, line, 0, fix));
    f.leg[0].flags = f.leg[1].flags = f.leg[2].flags = V2_SBX_L_DONE;
    T_ASSERT(sbn_goes_around(&f, line, 0, fix));   /* behind the runway nothing else is left */
    f.nleg = 3;
    T_ASSERT(!sbn_goes_around(&f, line, 3, fix));
    f.nleg = 0;
    T_ASSERT(!sbn_goes_around(&f, line, 3, fix));
}

static void test_signs(void)
{
    const sbx_nav *n = nav_world();
    v2_sbx_leg l;
    sbx_nav_pt q;
    sbx_pt from, out[60];
    size_t i, k;
    memset(&l, 0, sizeof l);
    memset(&q, 0, sizeof q);
    T_ASSERT(n != NULL);
    q.kind = SBX_NV_VOR;
    T_EQ_INT(sbn_sign_of(&q), SBN_SIGN_VOR);
    q.has_dme = 1;
    T_EQ_INT(sbn_sign_of(&q), SBN_SIGN_VORDME);
    q.kind = SBX_NV_NDB;
    T_EQ_INT(sbn_sign_of(&q), SBN_SIGN_NDB);
    q.kind = SBX_NV_FIX;
    T_EQ_INT(sbn_sign_of(&q), SBN_SIGN_FIX);
    snprintf(l.name, sizeof l.name, "DB501");
    T_EQ_INT(sbn_leg_sign(n, &l), SBN_SIGN_WAYPOINT);
    l.flags = V2_SBX_L_OVERFLY;
    T_EQ_INT(sbn_leg_sign(NULL, &l), SBN_SIGN_FLYOVER);
    l.flags = V2_SBX_L_FAF;
    T_EQ_INT(sbn_leg_sign(n, &l), SBN_SIGN_FAF);
    l.flags = V2_SBX_L_MAP;
    snprintf(l.name, sizeof l.name, "28L");
    T_EQ_INT(sbn_leg_sign(n, &l), SBN_SIGN_RUNWAY);
    l.flags = 0;
    snprintf(l.name, sizeof l.name, "(VECT)");
    T_ASSERT(sbn_leg_sign(n, &l) == SBN_SIGN_DOT && sbn_vectors(&l));
    snprintf(l.name, sizeof l.name, "DB501");
    T_ASSERT(!sbn_vectors(&l));
    l.flags = V2_SBX_L_GAP;
    T_ASSERT(sbn_vectors(&l));
    i = sbx_nav_find(n, "XDB", middle(), "", 0); /* a VOR is one also in a flight plan */
    T_ASSERT(i != SBX_NAV_NONE);
    snprintf(l.name, sizeof l.name, "XDB");
    l.flags = 0;
    l.pos.lat_e7 = (int32_t)lround(sbx_nav_point(n, (uint32_t)i)->pos.lat * 1e7);
    l.pos.lon_e7 = (int32_t)lround(sbx_nav_point(n, (uint32_t)i)->pos.lon * 1e7);
    T_ASSERT(sbn_leg_sign(n, &l) == SBN_SIGN_VOR || sbn_leg_sign(n, &l) == SBN_SIGN_VORDME);
    l.pos.lat_e7 += 20000000; /* another place of that name */
    T_EQ_INT(sbn_leg_sign(n, &l), SBN_SIGN_WAYPOINT);
    T_EQ_INT(sbn_trans_ft(n, "XXDB"), 5000);
    T_EQ_INT(sbn_trans_ft(n, "ZZZZ"), 18000);
    T_EQ_INT(sbn_trans_ft(NULL, "XXDB"), 18000);
    /* a way that no line leads along yet: straight, unless the data has an arc */
    from = middle();
    k = sbn_leg_path(n, "XXDB", "I28L", from, &l, out, 60);
    T_ASSERT(k == 1u && fabs(out[0].lat - l.pos.lat_e7 * 1e-7) < 1e-9);
    T_EQ_INT(sbn_leg_path(NULL, "", "", from, &l, out, 60), 1);
    sbx_nav_drop(n);
}

/* Which hold of a plan a button takes back, and whether that needs the fix's name. */
static void test_hold(void)
{
    static const struct {
        const char *name;
        unsigned flags;
        int sec;
    } L[] = {{"AAA", V2_SBX_L_DONE | V2_SBX_L_HOLD, 0}, {"BBB", 0, 0}, {"BBB", V2_SBX_L_HOLD, 0}, {"CCC", V2_SBX_L_HOLD, 0}, {"DDD", V2_SBX_L_HOLD, 4}};
    static v2_sbx_fms f;
    size_t i;
    int first;
    memset(&f, 0, sizeof f);
    T_EQ_INT(sbn_hold(&f, 0, "", &first), -1);
    for (i = 0; i < sizeof L / sizeof *L; i++) {
        memcpy(f.leg[i].name, L[i].name, 4);
        f.leg[i].flags = L[i].flags;
        f.leg[i].sec = (uint8_t)L[i].sec;
    }
    f.nleg = (uint32_t)i;
    T_EQ_INT(sbn_hold(&f, 0, "", &first), 2);
    T_ASSERT(sbn_hold(&f, 0, "BBB", &first) == 2 && first == 1);
    T_ASSERT(sbn_hold(&f, 0, "CCC", &first) == 3 && first == 0);
    T_EQ_INT(sbn_hold(&f, 0, "AAA", &first), -1); /* it was there */
    T_EQ_INT(sbn_hold(&f, 0, "DDD", &first), -1); /* only after a missed approach */
    T_EQ_INT(sbn_hold(&f, 1, "DDD", &first), 4);
}

void suite_gui_sbxnav(void)
{
    T_CASE("which hold is taken back");
    test_hold();
    T_CASE("sbxnav: a flight along its line");
    test_course();
    T_CASE("sbxnav: a missed approach");
    test_around();
    T_CASE("sbxnav: symbols");
    test_signs();
    T_CASE("sbxnav: what the map shows");
    test_points();
    T_CASE("sbxnav: a map of a piece of the whole world");
    test_whole_world();
    T_CASE("sbxnav: procedures");
    test_procs();
    T_CASE("sbxnav: words");
    test_words();
    T_CASE("sbxtry: what is shown is what happens");
    test_try();
    test_adds();
    T_CASE("sbxtry: whatever was done before");
    test_try_any();
    T_CASE("sbxtry: whatever was done before");
    test_try_any();
    T_CASE("sbxnav: twenty thousand");
    test_many();
}
