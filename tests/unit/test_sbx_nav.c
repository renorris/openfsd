/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Navigation data (sweatbox/navdata.h): the builder, the queries and the file,
 * on the invented world of nav_world.h and on small ones made here. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "nav_world.h"
#include "suites.h"
#include "sweatbox/navset.h"
#include "text/sweatbox.h"

#define USUAL (1u << SBX_NV_FIX | 1u << SBX_NV_VOR | 1u << SBX_NV_DME | 1u << SBX_NV_NDB)
#define NEAR(a, b, by) (fabs((double)(a) - (double)(b)) <= (by))

static sbx_pt pt(double lat, double lon)
{
    sbx_pt p;
    p.lat = lat;
    p.lon = lon;
    return p;
}

static sbx_pt here(void) { return pt(NAV_WORLD_LAT, NAV_WORLD_LON); }

static const char *id_of(const sbx_nav *n, uint32_t i)
{
    const sbx_nav_pt *p = sbx_nav_point(n, i);
    return p != NULL ? p->id : "-";
}

/* What was said, against a text of locale/en.toml with these values. */
static int was_said(const sbx_issues *is, const char *want)
{
    size_t i;
    for (i = 0; i < is->n; i++)
        if (strcmp(is->v[i].text, want) == 0)
            return 1;
    return 0;
}

/* ---- small worlds -------------------------------------------------------------- */

static void add_pt(sbx_navb *b, int kind, const char *id, const char *region, const char *apt, sbx_pt at)
{
    sbx_nav_pt p;
    memset(&p, 0, sizeof p);
    snprintf(p.id, sizeof p.id, "%s", id);
    snprintf(p.region, sizeof p.region, "%s", region);
    snprintf(p.apt, sizeof p.apt, "%s", apt);
    p.kind = (unsigned char)kind;
    p.pos = at;
    T_EQ_INT(sbx_navb_point(b, &p), 0);
}

static sbx_navb_ref named(int kind, const char *id, const char *region, const char *apt)
{
    sbx_navb_ref r;
    memset(&r, 0, sizeof r);
    snprintf(r.id, sizeof r.id, "%s", id);
    snprintf(r.region, sizeof r.region, "%s", region);
    snprintf(r.apt, sizeof r.apt, "%s", apt);
    r.kind = (unsigned char)kind;
    return r;
}

static sbx_navb_leg bare(int term)
{
    sbx_navb_leg l;
    memset(&l, 0, sizeof l);
    l.leg.term = (unsigned char)term;
    l.leg.theta = l.leg.rho = l.leg.course = l.leg.dist = -1;
    return l;
}

static void add_airway(sbx_navb *b, const char *id, const char *a, const char *z, int dir)
{
    sbx_navb_ref ra = named(0, a, "", ""), rz = named(0, z, "", "");
    T_EQ_INT(sbx_navb_airway(b, id, &ra, &rz, 1000, 2000, dir), 0);
}

static const sbx_nav *make(sbx_navb *b, const char *icao, unsigned radius, unsigned apt_nm, sbx_issues *is)
{
    sbx_navb_cut cut;
    const sbx_nav *n = NULL;
    char err[300] = "";
    memset(&cut, 0, sizeof cut);
    cut.icao = icao;
    cut.radius_nm = radius;
    cut.apt_nm = apt_nm;
    if (is != NULL)
        sbx_navb_have_spaces(b); /* and there are none near: nothing to say about that */
    T_EQ_INT(sbx_navb_make(b, &cut, &n, is, TEXT_ENGLISH, err, sizeof err), 0);
    T_EQ_STR(err, "");
    return n;
}

/* ---- what must be true of every set ------------------------------------------------ */

static void check_set(const sbx_nav *n)
{
    size_t i, k;
    unsigned bad = 0;
    for (i = 0; i < n->npt; i++)
        bad += !nav_pt_ok(&n->pt[i]) || (i > 0 && nav_pt_cmp(&n->pt[i - 1u], &n->pt[i]) >= 0);
    T_EQ_INT(bad, 0);
    for (i = 0; i < n->naw; i++) {
        bad += !nav_airway_ok(n->aw[i].p, n->aw[i].n) || (i > 0 && strcmp(n->aw[i - 1u].id, n->aw[i].id) >= 0);
        for (k = 0; k < n->aw[i].n; k++)
            bad += n->aw[i].p[k].pt >= n->npt;
    }
    T_EQ_INT(bad, 0);
    for (i = 0; i < n->nrt; i++) {
        const sbx_nav_route *r = &n->rt[i];
        bad += !nav_route_ok(r) || r->nleg == 0 || (i > 0 && nav_route_cmp(r - 1, r) >= 0);
        bad += r->apt >= n->npt || n->pt[r->apt].kind != SBX_NV_AIRPORT;
        for (k = 0; k < r->nleg; k++) {
            const sbx_nav_leg *l = &r->leg[k];
            bad += !nav_leg_ok(l) || (l->fix != SBX_NAV_NONE && l->fix >= n->npt) || (l->rec != SBX_NAV_NONE && l->rec >= n->npt) ||
                   (l->center != SBX_NAV_NONE && l->center >= n->npt);
        }
    }
    T_EQ_INT(bad, 0);
    for (i = 0; i < n->nhold; i++)
        bad += !nav_hold_ok(&n->hold[i]) || n->hold[i].fix >= n->npt || (i > 0 && n->hold[i - 1u].fix > n->hold[i].fix);
    T_EQ_INT(bad, 0);
}

/* ---- the invented world --------------------------------------------------------------- */

static void test_world(const sbx_nav *n)
{
    sbx_nav_about a;
    int seen[SBX_PT_COUNT] = {0};
    size_t i, k;
    T_CASE("the invented world");
    check_set(n);
    sbx_nav_get_about(n, &a);
    T_EQ_STR(a.icao, "XXDB");
    T_EQ_STR(a.cycle, "2613");
    T_EQ_STR(a.from, "2026-12-24");
    T_EQ_STR(a.to, "2027-01-20");
    T_EQ_STR(a.source, "made up");
    T_EQ_INT(a.radius_nm, 600);
    T_EQ_INT(a.apt_nm, 600);
    T_EQ_INT(a.airports, 3);
    T_EQ_INT(a.points, sbx_nav_points(n));
    for (i = 0; i < n->nrt; i++)
        for (k = 0; k < n->rt[i].nleg; k++)
            seen[n->rt[i].leg[k].term]++;
    for (i = SBX_PT_IF; i < SBX_PT_COUNT; i++)
        if (seen[i] == 0)
            t_fail(__FILE__, __LINE__, "no leg with path terminator %d", (int)i);
}

/* The geometry is what the legs say: other tests fly it. */
static void test_geometry(const sbx_nav *n)
{
    size_t i, k;
    T_CASE("the invented world's geometry");
    for (i = 0; i < n->nrt; i++) {
        const sbx_nav_route *r = &n->rt[i];
        const sbx_nav_pt *from = NULL;
        double ft = 0;
        for (k = 0; k < r->nleg; k++) {
            const sbx_nav_leg *l = &r->leg[k];
            const sbx_nav_pt *f = sbx_nav_point(n, l->fix), *rec = sbx_nav_point(n, l->rec), *c = sbx_nav_point(n, l->center);
            if (f != NULL && rec != NULL && l->rho > 0.5f && l->term != SBX_PT_FD) {
                T_ASSERT(NEAR(sbx_dist_nm(rec->pos, f->pos), l->rho, 0.05));
                T_ASSERT(fabs(sbx_angle(sbx_bearing(rec->pos, f->pos), l->theta + (double)rec->var)) < 1.0);
            }
            if (l->term == SBX_PT_RF && from != NULL) {
                T_ASSERT(NEAR(sbx_dist_nm(from->pos, c->pos), l->radius, 0.01));
                T_ASSERT(NEAR(sbx_dist_nm(f->pos, c->pos), l->radius, 0.01));
            }
            if (l->vangle < 0 && from != NULL && l->term != SBX_PT_RF) { /* 3 degrees down to the next altitude */
                double want = sbx_dist_nm(from->pos, f->pos) * 6076.1155 * tan(3.0 * 3.14159265358979 / 180.0);
                T_ASSERT(NEAR(ft - l->alt1, want, r->type == 'I' ? 100 : 60));
            }
            if (l->flags & SBX_NL_MAP) {
                T_EQ_INT(f->kind, SBX_NV_RUNWAY);
                T_EQ_STR(f->id, r->rwy);
                T_ASSERT(l->alt1 == NAV_WORLD_ELEV + 50);
            }
            if (f != NULL) {
                from = f;
                ft = l->alt == SBX_ALT_GLIDE ? l->alt2 : l->alt1;
            }
        }
    }
    { /* a localizer's course and variation: the true course of its runway */
        uint32_t loc = sbx_nav_find(n, "IXL", here(), "XXDB", 1u << SBX_NV_LOC), rw = sbx_nav_find(n, "28L", here(), "XXDB", 1u << SBX_NV_RUNWAY);
        const sbx_nav_pt *l = sbx_nav_point(n, loc), *t = sbx_nav_point(n, rw);
        T_ASSERT(l != NULL && t != NULL);
        if (l != NULL && t != NULL) {
            T_ASSERT(NEAR(sbx_norm360((double)l->course + (double)l->var), sbx_bearing(t->pos, l->pos), 0.03));
            T_ASSERT(NEAR(sbx_dist_nm(t->pos, l->pos), 1.56, 0.001));
            T_EQ_STR(l->name, "28L ILS CAT III");
            T_EQ_INT(l->khz, 108900);
            T_ASSERT(l->has_gs && l->gs == 3.0f && t->length_ft == 8507.0f);
        }
    }
}

static void test_apt(void)
{
    sbx_apt a;
    sbx_issues is;
    sbx_runway r;
    buf b;
    const sbx_nav *n = nav_world();
    size_t i;
    T_CASE("the invented airport on the ground");
    T_EQ_INT(nav_world_apt(&a), 0);
    sbx_issues_init(&is);
    sbx_apt_check(&a, &is);
    T_EQ_INT(is.errors, 0);
    for (i = 0; i < is.n; i++)
        t_fail(__FILE__, __LINE__, "%s", is.v[i].text);
    for (i = 0; n != NULL && i < n->npt; i++) {
        if (n->pt[i].kind != SBX_NV_RUNWAY || strcmp(n->pt[i].apt, "XXDB") != 0)
            continue;
        T_EQ_INT(sbx_apt_runway(&a, n->pt[i].id, &r), 0);
        T_ASSERT(sbx_dist_ft(r.threshold, n->pt[i].pos) < 1);
        T_ASSERT(NEAR(r.length_ft, n->pt[i].length_ft, 20));
        T_ASSERT(fabs(sbx_angle(r.course, (double)n->pt[i].course + (double)n->pt[i].var)) < 0.05);
    }
    buf_init(&b, SBX_FILE_MAX);
    T_EQ_INT(sbx_apt_write(&a, &b, &is), 0);
    buf_free(&b);
    sbx_issues_free(&is);
    sbx_apt_free(&a);
    sbx_nav_drop(n);
}

/* ---- finding ------------------------------------------------------------------------------ */

static void test_find(const sbx_nav *n)
{
    static const struct {
        const char *name, *apt;
        unsigned kinds;
        double lat, lon;     /* 0, 0: at the airport */
        const char *region, *whose;
        int kind;            /* 0: none */
    } v[] = {
        {"XDB", "XXDB", 0, 0, 0, "XX", "", SBX_NV_VOR},
        {"xdb", NULL, 0, 0, 0, "XX", "", SBX_NV_VOR},
        {"LUMIX", "XXDB", 0, 0, 0, "XX", "", SBX_NV_FIX},
        {"DB401", "XXDB", 0, 0, 0, "XX", "XXDB", SBX_NV_FIX},
        {"DB401", "xxdk", 0, 0, 0, "XX", "XXDK", SBX_NV_FIX},   /* its own, although the other is nearer */
        {"DB401", NULL, 0, 0, 0, "", "", 0},                    /* a terminal fix is nobody's */
        {"DB401", "XXFA", 0, 0, 0, "", "", 0},
        {"ROSDI", "XXDB", 0, 0, 0, "XX", "", SBX_NV_FIX},       /* two of them: the nearer one */
        {"ROSDI", "XXDB", 0, 49.6, -4.2, "YY", "", SBX_NV_FIX},
        {"BRV", "XXDB", 0, 0, 0, "XX", "", SBX_NV_VOR},
        {"BRV", "XXDB", 1u << SBX_NV_NDB, 0, 0, "YY", "", SBX_NV_NDB},
        {"BRV", "XXDB", 1u << SBX_NV_FIX, 0, 0, "", "", 0},
        {"IXL", "XXDB", 0, 0, 0, "XX", "XXDB", SBX_NV_DME},
        {"IXL", "XXDB", 1u << SBX_NV_LOC, 0, 0, "XX", "XXDB", SBX_NV_LOC},
        {"28L", "XXDB", 1u << SBX_NV_RUNWAY, 0, 0, "", "XXDB", SBX_NV_RUNWAY},
        {"28L", "XXDB", 0, 0, 0, "", "", 0},
        {"XXDB", NULL, 1u << SBX_NV_AIRPORT, 0, 0, "XX", "", SBX_NV_AIRPORT},
        {"NOPE", "XXDB", 0, 0, 0, "", "", 0},
        {"", "XXDB", 0, 0, 0, "", "", 0},
        {"MUCHTOOLONG", "XXDB", 0, 0, 0, "", "", 0},
        {"LUMIX", "MUCHTOOLONG", 0, 0, 0, "XX", "", SBX_NV_FIX},
    };
    size_t i;
    T_CASE("points by name");
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        uint32_t k = sbx_nav_find(n, v[i].name, v[i].lat == 0 ? here() : pt(v[i].lat, v[i].lon), v[i].apt, v[i].kinds);
        const sbx_nav_pt *p = sbx_nav_point(n, k);
        t_checks++;
        if (v[i].kind == 0 ? k != SBX_NAV_NONE
                           : p == NULL || p->kind != v[i].kind || strcmp(p->region, v[i].region) != 0 || strcmp(p->apt, v[i].whose) != 0)
            t_fail(__FILE__, __LINE__, "%s (%u): %s %s %s", v[i].name, (unsigned)i, id_of(n, k), p ? p->region : "", p ? p->apt : "");
    }
    T_ASSERT(sbx_nav_point(n, (uint32_t)sbx_nav_points(n)) == NULL);
    T_ASSERT(sbx_nav_point(n, SBX_NAV_NONE) == NULL);
    /* nonsense for a place is no reason to fall over */
    T_ASSERT(sbx_nav_find(n, "ROSDI", pt(NAN, NAN), NULL, 0) != SBX_NAV_NONE);
}

static void test_place(const sbx_nav *n)
{
    static const struct {
        const char *text;
        double lat, lon;
    } at[] = {
        {"5325N00616W", 53.0 + 25.0 / 60, -(6.0 + 16.0 / 60)},
        {"532512N0061609W", 53.42, -(6.0 + 16.0 / 60 + 9.0 / 3600)},
        {"53N006W", 53, -6},
        {"53.42/-6.27", 53.42, -6.27},
        {"53.42,-6.27", 53.42, -6.27},
        {"-33.9/+151.2", -33.9, 151.2},
        {"53/-6", 53, -6},
        {"N5325.2W00616.1", 53.0 + 25.2 / 60, -(6.0 + 16.1 / 60)},
        {"n5325.2/w00616.1", 53.0 + 25.2 / 60, -(6.0 + 16.1 / 60)},
        {"5325.2N/00616.1W", 53.0 + 25.2 / 60, -(6.0 + 16.1 / 60)},
        {"N53.42W6.27", 53.42, -6.27},
        {"3354S15112E", -(33.0 + 54.0 / 60), 151.0 + 12.0 / 60},
        {"N532512.5W0061609.5", 53.0 + 25.0 / 60 + 12.5 / 3600, -(6.0 + 16.0 / 60 + 9.5 / 3600)},
    };
    static const char *const none[] = {"", "NOPE", "5361N00616W", "9100N00616W", "5325N18100W", "5325N", "5325N00616", "53.42", "53.42/", "/",
                                       "53.42/-6.27X", "XDB361020", "NOPE090020", "XDB/090", "XDB/400/20", "XDB/090/", "XDB//20", "XDB/-9/20", "XDB/9/-20",
                                       "XDB/090/20/3", "XDB/x/20", "XDB/090/9999", "53.42-6.27", "nan/nan", "1e1/1e1", "37", "N/W", "090020", "/090/20",
                                       "TOOLONG/090/20", "53252X0061609W", "00000000000000000000000000000000000000000000/0"};
    sbx_nav_pt p;
    const sbx_nav_pt *x;
    uint32_t i;
    size_t k;
    T_CASE("what an operator types");
    for (k = 0; k < sizeof at / sizeof at[0]; k++) {
        t_checks++;
        if (sbx_nav_place(n, at[k].text, here(), "XXDB", &p, &i) != 0 || i != SBX_NAV_NONE || !NEAR(p.pos.lat, at[k].lat, 1e-9) ||
            !NEAR(p.pos.lon, at[k].lon, 1e-9) || strcmp(p.id, SBX_NAV_PLACE) != 0 || p.kind != SBX_NV_FIX || p.name[0] == '\0')
            t_fail(__FILE__, __LINE__, "%s: %.6f %.6f \"%s\" \"%s\"", at[k].text, p.pos.lat, p.pos.lon, p.id, p.name);
    }
    for (k = 0; k < sizeof none / sizeof none[0]; k++) {
        t_checks++;
        if (sbx_nav_place(n, none[k], here(), "XXDB", &p, &i) == 0)
            t_fail(__FILE__, __LINE__, "\"%s\" is %s %.4f %.4f", none[k], p.id, p.pos.lat, p.pos.lon);
    }
    T_EQ_INT(sbx_nav_place(n, "lumix", here(), "XXDB", &p, &i), 0);
    T_EQ_STR(p.id, "LUMIX");
    T_EQ_STR(id_of(n, i), "LUMIX");
    T_EQ_INT(sbx_nav_place(n, "28l", here(), "XXDB", &p, &i), 0);
    T_EQ_INT(p.kind, SBX_NV_RUNWAY);
    T_EQ_INT(sbx_nav_place(n, "RW16", here(), "XXDB", &p, &i), 0);
    T_EQ_STR(p.id, "16");
    T_ASSERT(sbx_nav_place(n, "28L", here(), NULL, &p, &i) != 0);
    T_ASSERT(sbx_nav_place(n, "09", here(), "XXDB", &p, &i) != 0);
    T_EQ_INT(sbx_nav_place(n, "XXDK", here(), "XXDB", &p, &i), 0);
    T_EQ_INT(p.kind, SBX_NV_AIRPORT);
    T_EQ_INT(sbx_nav_place(n, "IXS", here(), "XXDB", &p, &i), 0);
    T_EQ_INT(p.kind, SBX_NV_LOC);
    /* by radial and distance: magnetic, with the station's variation */
    x = sbx_nav_point(n, sbx_nav_find(n, "XDB", here(), NULL, 0));
    for (k = 0; k < 3; k++) {
        static const char *const same[] = {"XDB090020", "xdb/090/20", "XDB/90/20.0"};
        T_EQ_INT(sbx_nav_place(n, same[k], here(), "XXDB", &p, &i), 0);
        T_EQ_INT(i, SBX_NAV_NONE);
        T_ASSERT(NEAR(sbx_dist_nm(x->pos, p.pos), 20, 1e-6));
        T_ASSERT(NEAR(sbx_bearing(x->pos, p.pos), 87, 1e-6));
        T_ASSERT(p.var > -4 && p.var < 0); /* the magnetic model's, for the place itself */
    }
    T_EQ_INT(sbx_nav_place(n, "DB401090020", here(), "XXDB", &p, &i), 0);
    T_EQ_STR(p.name, "DB401090020");
    T_EQ_INT(sbx_nav_place(n, "LUMIX360000", here(), "XXDB", &p, &i), 0);
}

typedef struct {
    size_t n;
    unsigned char *hit;
    size_t stop;
} seen_pts;

static int see(void *ud, uint32_t i)
{
    seen_pts *s = ud;
    T_ASSERT(s->hit == NULL || !s->hit[i]);
    if (s->hit != NULL)
        s->hit[i] = 1;
    return ++s->n == s->stop;
}

/* Everything within the circle is found, nothing twice, and nothing that is outside a box around it. */
static void check_around(const sbx_nav *n, sbx_pt at, double nm, unsigned kinds)
{
    seen_pts s;
    size_t i;
    unsigned missed = 0, far = 0;
    memset(&s, 0, sizeof s);
    s.hit = calloc(n->npt + 1u, 1);
    if (s.hit == NULL)
        return;
    sbx_nav_around(n, at, nm, kinds, see, &s);
    for (i = 0; i < n->npt; i++) {
        double d = sbx_dist_nm(at, n->pt[i].pos);
        int want = ((kinds ? kinds : USUAL) >> n->pt[i].kind & 1u) != 0;
        missed += want && d <= nm && !s.hit[i];
        far += s.hit[i] && (!want || (fabs(at.lat) + nm / 60 < 80 && d > nm * 2 + 1));
    }
    T_EQ_INT(missed, 0);
    T_EQ_INT(far, 0);
    free(s.hit);
}

static void test_around(const sbx_nav *n)
{
    static const double miles[] = {0, 0.5, 10, 61, 300, 1000, 5400, 30000};
    seen_pts s;
    sbx_navb *b = sbx_navb_new();
    const sbx_nav *m;
    size_t i, k;
    char id[8];
    T_CASE("points around a place");
    for (i = 0; i < sizeof miles / sizeof miles[0]; i++) {
        check_around(n, here(), miles[i], 0);
        check_around(n, here(), miles[i], 1u << SBX_NV_RUNWAY | 1u << SBX_NV_LOC | 1u << SBX_NV_AIRPORT);
        check_around(n, pt(53.0, -6.0), miles[i], 0); /* on the edge of a square */
    }
    memset(&s, 0, sizeof s);
    s.stop = 3;
    sbx_nav_around(n, here(), 300, 0, see, &s);
    T_EQ_INT(s.n, 3);
    s.stop = 0;
    s.n = 0;
    sbx_nav_around(n, here(), NAN, 0, see, &s);
    sbx_nav_around(n, here(), -1, 0, see, &s);
    sbx_nav_around(n, pt(NAN, 0), 100, 0, see, &s);
    sbx_nav_around(n, pt(0, INFINITY), 100, 0, see, &s);
    T_EQ_INT(s.n, 0);
    /* across 180 degrees and at a pole */
    add_pt(b, SBX_NV_AIRPORT, "ZZDL", "ZZ", "", pt(-17, 179.5));
    for (i = 0; i < 400; i++) {
        double lon = sbx_angle(0, 170.0 + (double)(i % 20) * 1.01), lat = -27.0 + (double)(i / 20) * 1.03;
        snprintf(id, sizeof id, "D%03u", (unsigned)i);
        add_pt(b, SBX_NV_FIX, id, "ZZ", "", pt(lat, lon));
    }
    add_pt(b, SBX_NV_FIX, "WEST", "ZZ", "", pt(-17, -180));
    add_pt(b, SBX_NV_FIX, "EAST", "ZZ", "", pt(-17, 180));
    m = make(b, "ZZDL", 900, 0, NULL);
    for (k = 0; m != NULL && k < sizeof miles / sizeof miles[0]; k++) {
        check_around(m, pt(-17, 179.5), miles[k], 0);
        check_around(m, pt(-17, -179.5), miles[k], 0);
        check_around(m, pt(-17, 180), miles[k], 0);
        check_around(m, pt(-17, -180), miles[k], 0);
        check_around(m, pt(-90, 0), miles[k], 0);
        check_around(m, pt(89.9, 10), miles[k], 0);
    }
    T_ASSERT(m != NULL && sbx_nav_find(m, "WEST", pt(-17, 179), NULL, 0) != SBX_NAV_NONE);
    sbx_nav_drop(m);
    sbx_navb_free(b);
}

static void test_complete(const sbx_nav *n)
{
    uint32_t v[100];
    size_t k, i;
    double last = 0;
    T_CASE("completing names");
    k = sbx_nav_complete(n, "db4", here(), "XXDB", 0, v, 100);
    T_EQ_INT(k, 6); /* those of XXDB, not XXDK's DB401 */
    for (i = 0; i < k; i++) {
        const sbx_nav_pt *p = sbx_nav_point(n, v[i]);
        T_ASSERT(strncmp(p->id, "DB4", 3) == 0 && strcmp(p->apt, "XXDB") == 0);
        T_ASSERT(sbx_dist_nm(here(), p->pos) >= last);
        last = sbx_dist_nm(here(), p->pos);
    }
    T_EQ_INT(sbx_nav_complete(n, "ROSDI", here(), "XXDB", 0, v, 100), 1); /* a name once, and the nearest */
    T_EQ_STR(sbx_nav_point(n, v[0])->region, "XX");
    T_EQ_INT(sbx_nav_complete(n, "", here(), "XXDB", 0, v, 5), 5);
    for (i = 0; i < 5; i++) { /* any name: the nearest five, in order */
        size_t j, nearer = 0;
        double d = sbx_dist_nm(here(), sbx_nav_point(n, v[i])->pos);
        for (j = 0; j < sbx_nav_points(n); j++) {
            const sbx_nav_pt *p = sbx_nav_point(n, (uint32_t)j);
            nearer += p->kind <= SBX_NV_NDB && (p->apt[0] == '\0' || strcmp(p->apt, "XXDB") == 0) && sbx_dist_nm(here(), p->pos) < d &&
                      strcmp(p->id, sbx_nav_point(n, v[i])->id) != 0;
        }
        T_ASSERT(nearer >= i && nearer <= i + 2u); /* a navaid can be there twice */
    }
    T_EQ_STR(id_of(n, v[0]), "XDB");
    T_EQ_INT(sbx_nav_complete(n, "", here(), "XXDB", 0, v, 0), 0);
    T_EQ_INT(sbx_nav_complete(n, "2", here(), "XXDB", 1u << SBX_NV_RUNWAY, v, 9), 2);
    T_EQ_INT(sbx_nav_complete(n, "ZZZZ", here(), "XXDB", 0, v, 9), 0);
    T_EQ_INT(sbx_nav_complete(n, "DB4011", here(), "XXDB", 0, v, 9), 0);
    k = sbx_nav_complete(n, "db4", here(), "XXDK", 0, v, 100); /* those of another airport */
    T_ASSERT(k > 0 && strcmp(sbx_nav_point(n, v[0])->apt, "XXDK") == 0);
    T_EQ_INT(sbx_nav_complete(n, "db4", here(), "", 0, v, 100), 0); /* of none */
    T_EQ_INT(sbx_nav_complete(n, "db4", here(), NULL, 0, v, 100), 0);
    T_EQ_INT(sbx_nav_complete(n, "ROSDI", here(), NULL, 0, v, 100), 1);
}

/* ---- airways ---------------------------------------------------------------------------------- */

/* "SOKRA>LUMIX>CAV-BANOR-PELIX| ZEBAL...": an airway as a line. */
static const char *drawn(const sbx_nav *n, const char *id)
{
    static char s[600];
    const sbx_nav_airway *w = sbx_nav_airway_find(n, id);
    size_t i, k = 0;
    s[0] = '\0';
    for (i = 0; w != NULL && i < w->n && k < sizeof s; i++)
        k += (size_t)snprintf(s + k, sizeof s - k, "%s%s", id_of(n, w->p[i].pt), w->p[i].end ? "|" : w->p[i].dir == 1 ? ">" : w->p[i].dir == 2 ? "<" : "-");
    return s;
}

static void test_airways(const sbx_nav *n)
{
    const sbx_nav_airway *w;
    sbx_navb *b;
    const sbx_nav *m;
    size_t i;
    T_CASE("airways");
    T_EQ_STR(drawn(n, "UX14"), "SOKRA>LUMIX>CAV-BANOR-PELIX|ZEBAL-ZORIN-ZUMEK|");
    T_EQ_STR(drawn(n, "ux14"), drawn(n, "UX14"));
    T_EQ_STR(drawn(n, "X7"), "KUGAN-CAV-XDB-BRV-VELBO|");
    T_EQ_STR(drawn(n, "X21"), "OSTIM-XDB-TEVKA|ROSDI-XDB|"); /* straight on where it forks */
    T_EQ_INT(sbx_nav_airways(n), 3);
    T_ASSERT(sbx_nav_airway_at(n, 3) == NULL);
    T_ASSERT(sbx_nav_airway_find(n, "X8") == NULL && sbx_nav_airway_find(n, "MUCHTOOLONG") == NULL);
    w = sbx_nav_airway_find(n, "X7"); /* the lower and the upper airspace are one */
    T_ASSERT(w != NULL && w->p[1].min_ft == 5000 && w->p[1].max_ft == 66000 && w->p[2].min_ft == 4000);
    T_ASSERT(w != NULL && w->p[4].min_ft == 0 && w->p[4].max_ft == 0);

    b = sbx_navb_new();
    add_pt(b, SBX_NV_AIRPORT, "ZZAA", "ZZ", "", pt(0, 0));
    for (i = 0; i < 26; i++) {
        char id[2];
        id[0] = (char)('A' + i);
        id[1] = '\0';
        add_pt(b, SBX_NV_FIX, id, "ZZ", "", pt(sin((double)i / 3) * 2, (double)i / 4 - 3));
    }
    add_pt(b, SBX_NV_FIX, "FAR", "ZZ", "", pt(10, 10));
    add_pt(b, SBX_NV_FIX, "FARR", "ZZ", "", pt(12, 12));
    add_airway(b, "ONE", "C", "B", 1);          /* flown from C to A: so it is listed */
    add_airway(b, "ONE", "B", "A", 1);
    add_airway(b, "TWO", "C", "B", 2);          /* one way against another */
    add_airway(b, "TWO", "A", "B", 0);
    add_airway(b, "TWO", "D", "C", 2);
    add_airway(b, "RING", "A", "B", 0);
    add_airway(b, "RING", "C", "A", 0);
    add_airway(b, "RING", "B", "C", 0);
    add_airway(b, "BOTH", "A", "B", 1);         /* the same piece, each way once */
    add_airway(b, "BOTH", "A", "B", 2);
    add_airway(b, "OUT", "Z", "FAR", 0);        /* a point outside, because a piece needs it */
    add_airway(b, "OUT", "FAR", "FARR", 0);
    add_airway(b, "LOST", "A", "NOPE", 0);
    add_airway(b, "SELF", "A", "A", 0);
    add_airway(b, "BAD NAME", "A", "B", 0);
    m = make(b, "ZZAA", 300, 0, NULL);
    if (m != NULL) {
        T_EQ_STR(drawn(m, "ONE"), "C>B>A|");
        T_EQ_STR(drawn(m, "TWO"), "A-B>C>D|");
        T_EQ_STR(drawn(m, "RING"), "A-B-C-A|");
        T_EQ_STR(drawn(m, "BOTH"), "A-B|");
        T_EQ_STR(drawn(m, "OUT"), "FAR-Z|");
        T_EQ_INT(sbx_nav_airways(m), 5);
        T_ASSERT(sbx_nav_find(m, "FARR", pt(0, 0), NULL, 0) == SBX_NAV_NONE);
        check_set(m);
    }
    sbx_nav_drop(m);
    sbx_navb_free(b);
}

/* Any net of pieces: each of them is in the airway once, and nothing else is. */
static void test_airway_nets(void)
{
    unsigned x = 12345, round;
    T_CASE("airways of any shape");
    for (round = 0; round < 60; round++) {
        unsigned char want[12][12], got[12][12];
        sbx_navb *b = sbx_navb_new();
        const sbx_nav *m;
        const sbx_nav_airway *w;
        size_t i, k, n = 1 + round % 25;
        memset(want, 0, sizeof want);
        memset(got, 0, sizeof got);
        add_pt(b, SBX_NV_AIRPORT, "ZZAA", "ZZ", "", pt(0, 0));
        for (i = 0; i < 12; i++) {
            char id[2] = {(char)('A' + (char)i), '\0'};
            x = x * 1103515245u + 12345u;
            add_pt(b, SBX_NV_FIX, id, "ZZ", "", pt((double)(x >> 16 & 255u) / 100, (double)(x >> 8 & 255u) / 100));
        }
        for (i = 0; i < n; i++) {
            char p[2] = {0, 0}, q[2] = {0, 0};
            unsigned u, v, d;
            x = x * 1103515245u + 12345u;
            u = (x >> 16) % 12u;
            v = (x >> 20) % 12u;
            d = (x >> 24) % 3u;
            if (u == v || want[u][v] != 0)
                continue;
            p[0] = (char)('A' + (char)u);
            q[0] = (char)('A' + (char)v);
            want[u][v] = (unsigned char)(1u + d);
            want[v][u] = (unsigned char)(d == 0 ? 1u : 4u - d);
            add_airway(b, "NET", p, q, (int)d);
        }
        m = make(b, "ZZAA", 600, 0, NULL);
        w = m != NULL ? sbx_nav_airway_find(m, "NET") : NULL;
        for (i = 0; w != NULL && i + 1u < w->n; i++) {
            const char *p = id_of(m, w->p[i].pt), *q = id_of(m, w->p[i + 1u].pt);
            unsigned d = w->p[i].dir;
            if (w->p[i].end)
                continue;
            T_EQ_INT(got[p[0] - 'A'][q[0] - 'A'], 0);
            got[p[0] - 'A'][q[0] - 'A'] = (unsigned char)(1u + d);
            got[q[0] - 'A'][p[0] - 'A'] = (unsigned char)(d == 0 ? 1u : 4u - d);
        }
        for (i = 0; i < 12; i++)
            for (k = 0; k < 12; k++)
                T_EQ_INT(got[i][k], want[i][k]);
        sbx_nav_drop(m);
        sbx_navb_free(b);
    }
}

/* ---- procedures, holds, altitudes ------------------------------------------------------------------ */

static void test_routes(const sbx_nav *n)
{
    static const struct {
        const char *trans, *runway;
        int yes;
    } serves[] = {
        {"28L", "28L", 1}, {"28L", "28R", 0}, {"28B", "28L", 1}, {"28B", "28R", 1}, {"28B", "28C", 1}, {"28B", "10L", 0}, {"ALL", "10L", 1},
        {"", "16", 1}, {"16", "16", 1}, {"09", "9", 1}, {"04L", "4L", 1}, {"4B", "04R", 1}, {"28", "28L", 0}, {"28L", "28", 0},
        {"NUGRA", "28L", 0}, {"28L", "", 0}, {"28L", "XX", 0}, {"all", "28", 1},
    };
    const sbx_nav_route *r, *q;
    size_t i, k;
    T_CASE("procedures");
    for (i = 0; i < sizeof serves / sizeof serves[0]; i++) {
        t_checks++;
        if (sbx_nav_serves(serves[i].trans, serves[i].runway) != serves[i].yes)
            t_fail(__FILE__, __LINE__, "\"%s\" for \"%s\"", serves[i].trans, serves[i].runway);
    }
    k = sbx_nav_routes(n, "xxdb", &r);
    T_EQ_INT(k, 50);
    for (i = 0; i < k; i++)
        T_EQ_STR(id_of(n, r[i].apt), "XXDB");
    T_EQ_INT(sbx_nav_routes(n, "XXDK", &r), 1);
    T_EQ_STR(r->id, "LUMI1A");
    T_EQ_INT(sbx_nav_routes(n, "XXFA", &r), 1); /* 320 miles away: a flight can go there */
    T_EQ_STR(r->id, "FAFA1A");
    T_EQ_INT(sbx_nav_routes(n, "NOPE", &r), 0);
    r = sbx_nav_route_find(n, "XXDB", SBX_NP_SID, "lumi1a", SBX_NR_ENROUTE, "tevka");
    T_ASSERT(r != NULL && r->nleg == 2 && strcmp(id_of(n, r->leg[1].fix), "TEVKA") == 0);
    r = sbx_nav_route_find(n, "XXDB", SBX_NP_APPROACH, "I28L", SBX_NR_FINAL, NULL);
    T_ASSERT(r != NULL && r->type == 'I' && strcmp(r->rwy, "28L") == 0 && r->nleg == 6);
    T_ASSERT(r != NULL && (r->leg[3].flags & SBX_NL_MISSED) && r->leg[1].rec != SBX_NAV_NONE && r->leg[1].alt == SBX_ALT_GLIDE);
    T_ASSERT(sbx_nav_route_find(n, "XXDB", SBX_NP_STAR, "I28L", SBX_NR_FINAL, NULL) == NULL);
    T_ASSERT(sbx_nav_route_find(n, "XXDK", SBX_NP_APPROACH, "I28L", 0, NULL) == NULL);
    T_ASSERT(sbx_nav_route_find(n, "XXDB", SBX_NP_SID, "LUMI1A", SBX_NR_ENROUTE, "ROSDI") == NULL);
    /* a runway finds the part that serves it */
    r = sbx_nav_route_find(n, "XXDB", SBX_NP_SID, "LUMI1A", SBX_NR_RUNWAY, "28L");
    T_ASSERT(r != NULL && strcmp(r->trans, "28B") == 0);
    r = sbx_nav_route_find(n, "XXDB", SBX_NP_SID, "BANO1B", SBX_NR_RUNWAY, "10R");
    T_ASSERT(r != NULL && strcmp(r->trans, "10R") == 0);
    T_ASSERT(sbx_nav_route_find(n, "XXDB", SBX_NP_SID, "BANO1B", SBX_NR_RUNWAY, "28R") == NULL);
    r = sbx_nav_route_find(n, "XXDB", SBX_NP_SID, "ROSD2C", SBX_NR_COMMON, "16"); /* all in one part, for one runway */
    T_ASSERT(r != NULL && strcmp(r->trans, "16") == 0);
    T_ASSERT(sbx_nav_route_find(n, "XXDB", SBX_NP_SID, "ROSD2C", SBX_NR_COMMON, "34") == NULL);
    T_ASSERT(sbx_nav_route_find(n, "XXDB", SBX_NP_SID, "ROSD2C", SBX_NR_COMMON, "") == NULL);
    r = sbx_nav_route_find(n, "XXDB", SBX_NP_SID, "LUMI1A", SBX_NR_COMMON, "28L"); /* the one for every runway */
    q = sbx_nav_route_find(n, "XXDB", SBX_NP_SID, "LUMI1A", SBX_NR_COMMON, "");
    T_ASSERT(r != NULL && r == q);
    r = sbx_nav_route_find(n, "XXDB", SBX_NP_SID, "LUMI1A", 0, "28R"); /* rather the runway's own part */
    T_ASSERT(r != NULL && r->part == SBX_NR_RUNWAY);
}

static void test_holds(const sbx_nav *n)
{
    const sbx_nav_hold *h, *all;
    T_CASE("holds and minimum altitudes");
    T_EQ_INT(sbx_nav_holds(n, &all), 6);
    h = sbx_nav_hold_at(n, sbx_nav_find(n, "ROMAG", here(), "XXDB", 0));
    T_ASSERT(h != NULL && h->turn == 'R' && h->inbound == 8.0f && h->minutes == 1.0f && h->miles == 0.0f && h->min_ft == 4000 && h->kt == 210);
    h = sbx_nav_hold_at(n, sbx_nav_find(n, "BANOR", here(), "XXDB", 0));
    T_ASSERT(h != NULL && h->turn == 'L' && h->minutes == 0.0f && h->miles == 5.0f);
    h = sbx_nav_hold_at(n, sbx_nav_find(n, "XDB", here(), "XXDB", 0));
    T_ASSERT(h != NULL && h->min_ft == 4000); /* the lower one of two */
    T_ASSERT(sbx_nav_hold_at(n, sbx_nav_find(n, "LUMIX", here(), "XXDB", 0)) == NULL);
    T_ASSERT(sbx_nav_hold_at(n, SBX_NAV_NONE) == NULL);
    T_EQ_INT(sbx_nav_mora_ft(n, here()), 3200);
    T_EQ_INT(sbx_nav_mora_ft(n, pt(52.99, -6.27)), 4400);
    T_EQ_INT(sbx_nav_mora_ft(n, pt(54.0, 0.0)), 2100);
    T_EQ_INT(sbx_nav_mora_ft(n, pt(54.0, -0.01)), 2100);
    T_EQ_INT(sbx_nav_mora_ft(n, pt(10, 10)), 0);
    T_EQ_INT(sbx_nav_mora_ft(n, pt(NAN, 0)), 0);
}

static void test_mora_edges(void)
{
    static const struct {
        double lat, lon;
    } at[] = {{-17, 179.5}, {-17, -179.5}, {89, 10}, {-89.5, 0}, {0, 0}};
    size_t i;
    int la, lo;
    T_CASE("minimum altitudes at the edges of the map");
    for (i = 0; i < sizeof at / sizeof at[0]; i++) {
        sbx_navb *b = sbx_navb_new();
        const sbx_nav *n;
        unsigned bad = 0;
        add_pt(b, SBX_NV_AIRPORT, "ZZAA", "ZZ", "", pt(at[i].lat, at[i].lon));
        for (la = -90; la < 90; la++)
            for (lo = -180; lo < 180; lo++)
                T_EQ_INT(sbx_navb_mora(b, la, lo, 100 * (1 + (la + 90 + lo + 180) % 290)), 0);
        T_EQ_INT(sbx_navb_mora(b, 90, 0, 100) | sbx_navb_mora(b, 0, 500, 100) | sbx_navb_mora(b, 0, 0, -5), 0);
        n = make(b, "ZZAA", 300, 0, NULL);
        for (la = -90; n != NULL && la < 90; la++) {
            for (lo = -180; lo < 180; lo++) {
                sbx_pt p = pt(la + 0.5, lo + 0.5);
                int want = 100 * (1 + (la + 90 + lo + 180) % 290), got = sbx_nav_mora_ft(n, p);
                bad += got != want && (got != 0 || sbx_dist_nm(p, pt(at[i].lat, at[i].lon)) < 250);
            }
        }
        T_EQ_INT(bad, 0);
        T_ASSERT(n != NULL && sbx_nav_mora_ft(n, pt(-90, 180)) >= 0 && sbx_nav_mora_ft(n, pt(90, -180)) >= 0);
        sbx_nav_drop(n);
        sbx_navb_free(b);
    }
}

/* ---- names ---------------------------------------------------------------------------------------------- */

/* A set with one procedure ZZAA has, of these legs. */
static const sbx_nav *with_legs(sbx_navb *b, const sbx_navb_leg *l, size_t n, sbx_issues *is)
{
    T_EQ_INT(sbx_navb_route(b, "ZZAA", SBX_NP_SID, "TEST1A", SBX_NR_COMMON, "", "", '\0', l, n), 0);
    return make(b, "ZZAA", 900, 300, is);
}

/* The airport ZZAA with another one 10 miles beside it and one 200 miles away. */
static sbx_navb *three_airports(void)
{
    sbx_navb *b = sbx_navb_new();
    add_pt(b, SBX_NV_AIRPORT, "ZZAA", "ZZ", "", pt(0, 0));
    add_pt(b, SBX_NV_AIRPORT, "ZZBB", "ZZ", "", pt(0, 0.17));
    add_pt(b, SBX_NV_AIRPORT, "ZZCC", "ZZ", "", pt(0, 3.33));
    return b;
}

/* Where the fix or the recommended navaid of a leg to `r` is found. */
static const sbx_nav_pt *resolved(const char *what, sbx_navb *b, sbx_navb_ref r, const sbx_nav **keep)
{
    sbx_navb_leg l[2];
    const sbx_nav_route *t;
    const sbx_nav *n;
    size_t k;
    l[0] = bare(SBX_PT_VI);
    l[0].leg.course = 90;
    l[1] = bare(SBX_PT_TF);
    l[1].fix = r;
    n = with_legs(b, l, 2, NULL);
    k = n != NULL ? sbx_nav_routes(n, "ZZAA", &t) : 0;
    *keep = n;
    if (k != 1) {
        t_fail(__FILE__, __LINE__, "%s: not there", what);
        return NULL;
    }
    return sbx_nav_point(n, t->leg[1].fix);
}

#define RESOLVED(what, ref_, test)                    \
    do {                                              \
        const sbx_nav *n_;                            \
        const sbx_nav_pt *p = resolved(what, b, ref_, &n_); \
        T_ASSERT(p != NULL && (test));                \
        sbx_nav_drop(n_);                             \
        sbx_navb_free(b);                             \
    } while (0)

static void test_names(void)
{
    sbx_navb *b;
    T_CASE("which point a name means");
    /* a VHF navaid is said to be a VOR: first the DME of the airport's ILS, then en route */
    b = three_airports();
    add_pt(b, SBX_NV_VOR, "ABC", "ZZ", "", pt(1, 1));
    add_pt(b, SBX_NV_DME, "ABC", "ZZ", "ZZAA", pt(2, 2));
    add_pt(b, SBX_NV_DME, "ABC", "ZZ", "ZZBB", pt(0, 0.1));
    add_pt(b, SBX_NV_LOC, "ABC", "ZZ", "ZZAA", pt(3, 3));
    RESOLVED("own DME", named(SBX_NV_VOR, "ABC", "ZZ", "ZZAA"), p->kind == SBX_NV_DME && p->pos.lat == 2);
    b = three_airports();
    add_pt(b, SBX_NV_VOR, "ABC", "ZZ", "", pt(1, 1));
    add_pt(b, SBX_NV_FIX, "ABC", "ZZ", "", pt(0, 0.1));
    RESOLVED("VOR en route", named(SBX_NV_VOR, "ABC", "ZZ", "ZZAA"), p->kind == SBX_NV_VOR);
    b = three_airports();
    add_pt(b, SBX_NV_DME, "ABC", "ZZ", "", pt(1, 1));
    add_pt(b, SBX_NV_VOR, "ABC", "YY", "", pt(0, 0.1)); /* nearer, but another region's */
    RESOLVED("DME en route", named(SBX_NV_VOR, "ABC", "ZZ", "ZZAA"), p->kind == SBX_NV_DME);
    /* a terminal point that the airport shares with a neighbour: the nearest one that has it */
    b = three_airports();
    add_pt(b, SBX_NV_FIX, "CF10", "ZZ", "ZZCC", pt(0, 3.0));
    add_pt(b, SBX_NV_FIX, "CF10", "ZZ", "ZZBB", pt(0, 0.3));
    RESOLVED("neighbour's", named(SBX_NV_FIX, "CF10", "ZZ", "ZZAA"), strcmp(p->apt, "ZZBB") == 0);
    b = three_airports();
    add_pt(b, SBX_NV_FIX, "CF10", "ZZ", "ZZBB", pt(0, 0.1));
    add_pt(b, SBX_NV_FIX, "CF10", "ZZ", "ZZAA", pt(0, 0.4));
    RESOLVED("its own first", named(SBX_NV_FIX, "CF10", "ZZ", "ZZAA"), strcmp(p->apt, "ZZAA") == 0);
    b = three_airports();
    add_pt(b, SBX_NV_NDB, "AB", "ZZ", "ZZBB", pt(0, 0.1));
    add_pt(b, SBX_NV_FIX, "AB", "ZZ", "ZZBB", pt(0, 0.05));
    RESOLVED("an NDB", named(SBX_NV_NDB, "AB", "ZZ", "ZZAA"), p->kind == SBX_NV_NDB);
    b = three_airports();
    add_pt(b, SBX_NV_FIX, "CF10", "ZZ", "ZZBB", pt(0, 0.1));
    add_pt(b, SBX_NV_FIX, "CF10", "ZZ", "", pt(0, 3));
    RESOLVED("said to be en route", named(SBX_NV_FIX, "CF10", "ZZ", ""), p->apt[0] == '\0');
    /* without a region the nearest, and only kinds that fit */
    b = three_airports();
    add_pt(b, SBX_NV_FIX, "AMBIG", "ZZ", "", pt(0, 5));
    add_pt(b, SBX_NV_FIX, "AMBIG", "YY", "", pt(0, -4));
    add_pt(b, SBX_NV_FIX, "AMBIG", "XX", "", pt(50, 60));
    RESOLVED("nearest", named(0, "AMBIG", "", ""), p->pos.lon == -4);
    b = three_airports();
    add_pt(b, SBX_NV_RUNWAY, "09", "", "ZZAA", pt(0, -0.02));
    add_pt(b, SBX_NV_RUNWAY, "09", "", "ZZBB", pt(0, 0.001));
    RESOLVED("a runway", named(SBX_NV_RUNWAY, "RW9", "", "ZZAA"), p->kind == SBX_NV_RUNWAY && strcmp(p->apt, "ZZAA") == 0 && strcmp(p->id, "09") == 0);
    b = three_airports();
    RESOLVED("an airport", named(SBX_NV_AIRPORT, "ZZBB", "", "ZZBB"), p->kind == SBX_NV_AIRPORT && strcmp(p->id, "ZZBB") == 0);
}

/* A name with two meanings is the one beside the other fixes of the procedure, not beside the airport. */
static void test_neighbours(void)
{
    sbx_navb *b = three_airports();
    sbx_navb_leg l[4];
    const sbx_nav_route *r;
    const sbx_nav *n;
    size_t i;
    T_CASE("names by the points around them");
    add_pt(b, SBX_NV_FIX, "FIRST", "ZZ", "", pt(0, 2));
    add_pt(b, SBX_NV_FIX, "NEXT", "ZZ", "", pt(0, 7));
    add_pt(b, SBX_NV_FIX, "TWICE", "ZZ", "", pt(0, -1.5));
    add_pt(b, SBX_NV_FIX, "TWICE", "ZZ", "", pt(0, 5));
    add_pt(b, SBX_NV_FIX, "AGAIN", "ZZ", "", pt(0, -3));
    add_pt(b, SBX_NV_FIX, "AGAIN", "ZZ", "", pt(0, 6));
    for (i = 0; i < 4; i++)
        l[i] = bare(i ? SBX_PT_TF : SBX_PT_IF);
    l[0].fix = named(SBX_NV_FIX, "AGAIN", "ZZ", "");
    l[1].fix = named(SBX_NV_FIX, "TWICE", "ZZ", "");
    l[2].fix = named(SBX_NV_FIX, "NEXT", "ZZ", "");
    l[3].fix = named(SBX_NV_FIX, "TWICE", "ZZ", "");
    n = with_legs(b, l, 4, NULL);
    T_EQ_INT(sbx_nav_routes(n, "ZZAA", &r), 1);
    if (r != NULL) {
        T_ASSERT(sbx_nav_point(n, r->leg[0].fix)->pos.lon == 6);
        T_ASSERT(sbx_nav_point(n, r->leg[1].fix)->pos.lon == 5);
        T_ASSERT(sbx_nav_point(n, r->leg[3].fix)->pos.lon == 5);
    }
    sbx_nav_drop(n);
    sbx_navb_free(b);
}

/* What is missing costs the procedure, except a recommended navaid that the leg can do without. */
static void test_missing(void)
{
    static const struct {
        int term;
        int fix, rec;        /* 1: in the data, -1: not in the data, 0: not said */
        int kept;
    } v[] = {
        {SBX_PT_IF, 1, -1, 1}, {SBX_PT_TF, 1, -1, 1}, {SBX_PT_DF, 1, -1, 1}, {SBX_PT_CF, 1, -1, 1}, {SBX_PT_RF, 1, -1, 1},
        {SBX_PT_HA, 1, -1, 1}, {SBX_PT_HF, 1, -1, 1}, {SBX_PT_HM, 1, -1, 1}, {SBX_PT_PI, 1, -1, 1},
        {SBX_PT_AF, 1, -1, 0}, {SBX_PT_CD, 0, -1, 0}, {SBX_PT_CR, 0, -1, 0}, {SBX_PT_FD, 1, -1, 0}, {SBX_PT_VD, 0, -1, 0},
        {SBX_PT_VR, 0, -1, 0}, {SBX_PT_PI, 0, -1, 0},
        {SBX_PT_AF, 1, 1, 1}, {SBX_PT_CD, 0, 1, 1}, {SBX_PT_CR, 0, 1, 1}, {SBX_PT_FD, 1, 1, 1}, {SBX_PT_VD, 0, 1, 1}, {SBX_PT_VR, 0, 1, 1},
        {SBX_PT_TF, -1, 1, 0}, {SBX_PT_CF, -1, 0, 0}, {SBX_PT_IF, -1, -1, 0}, {SBX_PT_HM, -1, 0, 0}, {SBX_PT_RF, -1, 0, 0},
        {SBX_PT_VM, 0, 0, 1}, {SBX_PT_TF, 0, 0, 0},
    };
    size_t i;
    T_CASE("points that are missing");
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        sbx_navb *b = three_airports();
        sbx_navb_leg l[2];
        sbx_issues is;
        const sbx_nav *n;
        const sbx_nav_route *r;
        char want[300];
        add_pt(b, SBX_NV_FIX, "START", "ZZ", "", pt(0, 0.1));
        add_pt(b, SBX_NV_FIX, "THERE", "ZZ", "", pt(0, 0.3));
        add_pt(b, SBX_NV_FIX, "MIDDL", "ZZ", "", pt(0, 0.2));
        add_pt(b, SBX_NV_VOR, "REC", "ZZ", "", pt(0.1, 0.2));
        l[0] = bare(SBX_PT_IF);
        l[0].fix = named(SBX_NV_FIX, "START", "ZZ", "");
        l[1] = bare(v[i].term);
        l[1].leg.course = 90;
        l[1].leg.dist = 5;
        l[1].leg.theta = 100;
        l[1].leg.rho = 8;
        l[1].leg.turn = 'R';
        l[1].leg.alt = SBX_ALT_ABOVE;
        l[1].leg.alt1 = 2000;
        l[1].center = named(SBX_NV_FIX, "MIDDL", "ZZ", "");
        if (v[i].fix != 0)
            l[1].fix = named(SBX_NV_FIX, v[i].fix > 0 ? "THERE" : "GONE", "ZZ", "");
        if (v[i].rec != 0)
            l[1].rec = named(SBX_NV_VOR, v[i].rec > 0 ? "REC" : "NOREC", "ZZ", "ZZAA");
        sbx_issues_init(&is);
        n = with_legs(b, l, 2, &is);
        t_checks++;
        if (sbx_nav_routes(n, "ZZAA", &r) != (v[i].kept ? 1u : 0u))
            t_fail(__FILE__, __LINE__, "case %u: %s", (unsigned)i, v[i].kept ? "left out" : "kept");
        if (v[i].kept && r != NULL) {
            T_EQ_INT(r->leg[1].rec == SBX_NAV_NONE, v[i].rec != 1);
            T_ASSERT(v[i].rec == 1 || (r->leg[1].theta == -1.0f && r->leg[1].rho == -1.0f));
        }
        want[0] = '\0';
        if (v[i].fix < 0 || (!v[i].kept && v[i].rec < 0))
            snprintf(want, sizeof want, TE(sweatbox_nav_route_no_point), "TEST1A", "ZZAA", v[i].fix < 0 ? "GONE" : "NOREC");
        else if (v[i].rec < 0)
            snprintf(want, sizeof want, TE(sweatbox_nav_no_navaid), "TEST1A", "ZZAA", "NOREC");
        else if (!v[i].kept)
            snprintf(want, sizeof want, TE(sweatbox_nav_route_not_whole), "TEST1A", "ZZAA");
        T_EQ_INT(is.n, want[0] != '\0');
        T_ASSERT(want[0] == '\0' || was_said(&is, want));
        sbx_issues_free(&is);
        sbx_nav_drop(n);
        sbx_navb_free(b);
    }
}

/* Two airports have a runway 09, and the data does not say where that of ZZAA is: it is not the other one. */
static void test_other_runway(void)
{
    sbx_navb *b = three_airports();
    static const char *const apts[] = {"ZZAA", "ZZBB"};
    sbx_navb_leg l[2];
    const sbx_nav *n;
    const sbx_nav_route *r;
    sbx_issues is;
    char want[300];
    size_t i;
    T_CASE("the same runway at two airports");
    add_pt(b, SBX_NV_FIX, "FINAL", "ZZ", "", pt(0, -0.1));
    add_pt(b, SBX_NV_RUNWAY, "09", "", "ZZBB", pt(0, 0.15));
    for (i = 0; i < 2; i++) {
        l[0] = bare(SBX_PT_IF);
        l[0].fix = named(SBX_NV_FIX, "FINAL", "ZZ", "");
        l[1] = bare(SBX_PT_TF);
        l[1].fix = named(SBX_NV_RUNWAY, "09", "", apts[i]);
        T_EQ_INT(sbx_navb_route(b, apts[i], SBX_NP_APPROACH, "R09", SBX_NR_FINAL, "", "09", 'R', l, 2), 0);
        T_EQ_INT(sbx_navb_route(b, apts[i], SBX_NP_APPROACH, "R09", SBX_NR_TRANSITION, "FINAL", "09", 'R', l, 1), 0);
    }
    sbx_issues_init(&is);
    n = make(b, "ZZAA", 0, 0, &is);
    T_EQ_INT(sbx_nav_routes(n, "ZZBB", &r), 2);
    T_ASSERT(r != NULL && strcmp(sbx_nav_point(n, r[1].leg[1].fix)->apt, "ZZBB") == 0);
    T_EQ_INT(sbx_nav_routes(n, "ZZAA", &r), 0); /* and no transition to an approach that is not there */
    T_EQ_INT(is.n, 1);
    snprintf(want, sizeof want, TE(sweatbox_nav_route_no_point), "R09", "ZZAA", "09");
    T_ASSERT(was_said(&is, want));
    sbx_nav_drop(n);
    /* later somebody knows where it is: the builder is used again */
    add_pt(b, SBX_NV_RUNWAY, "9", "", "ZZAA", pt(0, -0.01));
    n = make(b, "ZZAA", 0, 0, &is);
    T_EQ_INT(sbx_nav_routes(n, "ZZAA", &r), 2);
    T_EQ_INT(is.n, 1);
    sbx_nav_drop(n);
    sbx_issues_free(&is);
    sbx_navb_free(b);
}

/* ---- the builder --------------------------------------------------------------------------------------------- */

static void test_mend(void)
{
    sbx_navb *b = three_airports();
    sbx_navb_leg l[5];
    const sbx_nav *n;
    const sbx_nav_route *r;
    size_t i;
    T_CASE("what a leg leaves open");
    add_pt(b, SBX_NV_FIX, "ONE", "ZZ", "", pt(0, 0.1));
    add_pt(b, SBX_NV_FIX, "TWO", "ZZ", "", pt(0, 0.3));
    add_pt(b, SBX_NV_VOR, "ARC", "ZZ", "", pt(0.2, 0.2));
    l[0] = bare(SBX_PT_CF);
    l[1] = bare(SBX_PT_CF);
    l[2] = bare(SBX_PT_HM);
    l[2].leg.course = 90;
    l[3] = bare(SBX_PT_AF);
    l[3].leg.turn = 'L';
    l[3].rec = named(SBX_NV_VOR, "ARC", "ZZ", "");
    l[4] = bare(SBX_PT_HA);
    l[4].leg.course = 90;
    l[4].leg.spd = SBX_SPD_MOST;                /* without a speed */
    l[4].leg.vangle = (float)NAN;
    l[4].leg.dist = INFINITY;
    for (i = 0; i < 5; i++)
        l[i].fix = named(SBX_NV_FIX, i % 2 ? "TWO" : "ONE", "ZZ", "");
    n = with_legs(b, l, 5, NULL);
    T_EQ_INT(sbx_nav_routes(n, "ZZAA", &r), 1);
    if (r != NULL) {
        T_EQ_INT(r->leg[0].term, SBX_PT_DF);
        T_EQ_INT(r->leg[1].term, SBX_PT_TF);
        T_ASSERT(r->leg[2].turn == 'R' && r->leg[2].dist == 1.0f && (r->leg[2].flags & SBX_NL_MINUTES));
        T_ASSERT(NEAR(r->leg[3].rho, sbx_dist_nm(pt(0.2, 0.2), pt(0, 0.3)), 0.006));
        T_EQ_INT(r->leg[4].term, SBX_PT_HF);
        T_ASSERT(r->leg[4].spd == SBX_SPD_NONE && r->leg[4].vangle == 0.0f && r->leg[4].dist == 1.0f);
    }
    check_set(n);
    sbx_nav_drop(n);
    sbx_navb_free(b);
}

/* What no source should say, and what comes of it: nothing. */
static void test_odd(void)
{
    static const struct {
        const char *id, *apt;
        int kind;
        double lat, lon;
    } v[] = {
        {"", "", SBX_NV_FIX, 0, 0},      {"A B", "", SBX_NV_FIX, 0, 0},    {"A\xC3", "", SBX_NV_FIX, 0, 0}, {"AB", "A/", SBX_NV_FIX, 0, 0},
        {"AB", "", 0, 0, 0},             {"AB", "", SBX_NV_KINDS, 0, 0},   {"AB", "", SBX_NV_FIX, 91, 0},   {"AB", "", SBX_NV_FIX, 0, 181},
        {"AB", "", SBX_NV_FIX, NAN, 0},  {"AB", "", SBX_NV_FIX, 0, INFINITY}, {"28L", "", SBX_NV_RUNWAY, 0, 0}, {"37", "ZZAA", SBX_NV_RUNWAY, 0, 0},
    };
    sbx_navb *b = three_airports();
    sbx_issues is;
    const sbx_nav *n = NULL;
    sbx_navb_cut cut;
    sbx_nav_pt p;
    const sbx_nav_pt *q;
    sbx_navb_ref r = named(0, "ODD", "", "");
    sbx_navb_leg l = bare(99);
    sbx_nav_hold h;
    char err[300], want[300];
    size_t i;
    T_CASE("what cannot be");
    for (i = 0; i < sizeof v / sizeof v[0]; i++)
        add_pt(b, v[i].kind, v[i].id, "ZZ", v[i].apt, pt(v[i].lat, v[i].lon));
    memset(&p, 0xFF, sizeof p); /* nothing has an end, and no number is one */
    p.kind = SBX_NV_FIX;
    memcpy(p.id, "odd", 4);
    memcpy(p.region, "", 1);
    memcpy(p.apt, "", 1);
    memset(p.name, 'x', sizeof p.name);
    p.pos = pt(1, 1);
    T_EQ_INT(sbx_navb_point(b, &p), 0);
    T_EQ_INT(sbx_navb_route(b, "ZZAA", SBX_NP_SID, "A1", SBX_NR_COMMON, "", "", '\0', &l, 1), 0);
    T_EQ_INT(sbx_navb_route(b, "ZZAA", 9, "A1", SBX_NR_COMMON, "", "", '\0', &l, 1), 0);
    T_EQ_INT(sbx_navb_route(b, "ZZAA", SBX_NP_SID, "A1", SBX_NR_FINAL, "", "", '\0', &l, 1), 0);
    T_EQ_INT(sbx_navb_route(b, "ZZAA", SBX_NP_SID, "", SBX_NR_COMMON, "", "", '\0', &l, 1), 0);
    T_EQ_INT(sbx_navb_route(b, "ZZAA", SBX_NP_SID, "A1", SBX_NR_COMMON, "", "", '\0', &l, 0), 0);
    T_EQ_INT(sbx_navb_route(b, "NONE", SBX_NP_SID, "A1", SBX_NR_COMMON, "", "", '\0', &l, 1), 0);
    memset(&h, 0xFF, sizeof h);
    T_EQ_INT(sbx_navb_hold(b, &r, &h), 0);
    h.inbound = 90;
    T_EQ_INT(sbx_navb_hold(b, &r, &h), 0);
    sbx_issues_init(&is);
    n = make(b, "zzaa", 0, 0, &is);
    snprintf(want, sizeof want, TE(sweatbox_nav_odd_points_other), 12u);
    T_ASSERT(was_said(&is, want));
    snprintf(want, sizeof want, TE(sweatbox_nav_route_not_whole), "A1", "ZZAA");
    T_ASSERT(was_said(&is, want));
    T_EQ_INT(sbx_nav_points(n), 4);
    q = sbx_nav_point(n, sbx_nav_find(n, "ODD", pt(0, 0), NULL, 0));
    T_ASSERT(q != NULL && strlen(q->name) == 25 && q->elev_ft == 0.0f && q->khz == 0 && fabs((double)q->var) < 30);
    T_ASSERT(q != NULL && sbx_nav_hold_at(n, sbx_nav_find(n, "ODD", pt(0, 0), NULL, 0)) != NULL);
    check_set(n);
    sbx_nav_drop(n);
    sbx_issues_free(&is);
    /* no such airport */
    memset(&cut, 0, sizeof cut);
    for (i = 0; i < 3; i++) {
        static const char *const no[] = {"NOPE", "ODD", "MUCHTOOLONG"};
        cut.icao = no[i];
        T_EQ_INT(sbx_navb_make(b, &cut, &n, NULL, TEXT_ENGLISH, err, sizeof err), -1);
        T_ASSERT(n == NULL);
        snprintf(want, sizeof want, TE(sweatbox_nav_no_airport), no[i]);
        T_EQ_STR(err, want);
    }
    sbx_navb_free(b);
    sbx_navb_free(NULL);
}

static void write_set(const sbx_nav *n, buf *b)
{
    buf_init(b, SBX_NAV_FILE_MAX);
    T_EQ_INT(n != NULL ? sbx_nav_write(n, b) : -1, 0);
}

static int same_file(const buf *a, const buf *b) { return a->len == b->len && a->len > 0 && memcmp(a->p, b->p, a->len) == 0; }

static void test_cut(void)
{
    sbx_navb *b = sbx_navb_new();
    const sbx_nav *n;
    const sbx_nav_route *r;
    sbx_nav_about a;
    buf x, y;
    T_CASE("the cut");
    T_EQ_INT(nav_world_fill(b), 0);
    n = make(b, "XXDB", 50, 20, NULL); /* LUMIX is 60 miles away, and a departure ends there */
    T_ASSERT(sbx_nav_find(n, "LUMIX", here(), NULL, 0) != SBX_NAV_NONE);
    T_ASSERT(sbx_nav_find(n, "ZORIN", here(), NULL, 0) == SBX_NAV_NONE);
    T_ASSERT(sbx_nav_find(n, "SOKRA", here(), NULL, 0) == SBX_NAV_NONE);
    T_EQ_STR(drawn(n, "UX14"), "LUMIX>CAV-BANOR-PELIX|"); /* PELIX: the other end of a piece */
    T_EQ_INT(sbx_nav_routes(n, "XXDK", &r), 0);
    T_ASSERT(sbx_nav_find(n, "XXDK", here(), NULL, 1u << SBX_NV_AIRPORT) != SBX_NAV_NONE);
    T_ASSERT(sbx_nav_find(n, "DK301", here(), "XXDK", 0) == SBX_NAV_NONE);
    sbx_nav_get_about(n, &a);
    T_EQ_INT(a.radius_nm, 50);
    T_EQ_INT(a.apt_nm, 20);
    T_EQ_INT(a.airports, 1);
    sbx_nav_drop(n);
    n = make(b, "XXFA", 0, 100, NULL); /* the same builder, for another airport, and what is far from it left out */
    T_EQ_INT(sbx_nav_routes(n, "XXFA", &r), 1);
    T_EQ_INT(sbx_nav_routes(n, "XXDB", &r), 0);
    check_set(n);
    sbx_nav_drop(n);
    n = make(b, "XXDB", 1000, 0, NULL);
    T_ASSERT(sbx_nav_find(n, "YYLO", here(), NULL, 1u << SBX_NV_AIRPORT) != SBX_NAV_NONE);
    sbx_nav_drop(n);
    /* and nothing of that has changed what comes out */
    n = make(b, "XXDB", 0, 0, NULL);
    write_set(n, &x);
    sbx_nav_drop(n);
    n = nav_world();
    write_set(n, &y);
    T_ASSERT(same_file(&x, &y));
    buf_free(&x);
    buf_free(&y);
    sbx_nav_drop(n);
    sbx_navb_free(b);
}

/* Not around an airport: everything. */
static void test_whole(void)
{
    sbx_navb *b = sbx_navb_new();
    const sbx_nav *n, *m, *back = NULL;
    const sbx_nav_route *r;
    sbx_nav_about a;
    buf x, y;
    char err[300] = "";
    T_CASE("the whole world");
    T_EQ_INT(nav_world_fill(b), 0);
    n = make(b, "", 0, 0, NULL);
    check_set(n);
    sbx_nav_get_about(n, &a);
    T_EQ_STR(a.icao, "");
    m = make(b, "XXDB", 0, 0, NULL);
    T_ASSERT(sbx_nav_points(n) > sbx_nav_points(m));
    T_ASSERT(sbx_nav_find(m, "YYLO", here(), NULL, 1u << SBX_NV_AIRPORT) == SBX_NAV_NONE);
    T_ASSERT(sbx_nav_find(n, "YYLO", here(), NULL, 1u << SBX_NV_AIRPORT) != SBX_NAV_NONE);
    T_ASSERT(sbx_nav_find(n, "LUMIX", here(), NULL, 0) != SBX_NAV_NONE && sbx_nav_find(n, "ZORIN", here(), NULL, 0) != SBX_NAV_NONE);
    T_ASSERT(sbx_nav_routes(n, "XXDB", &r) == sbx_nav_routes(m, "XXDB", &r) && sbx_nav_routes(n, "XXDK", &r) > 0 && sbx_nav_routes(n, "XXFA", &r) > 0);
    T_ASSERT(n->naw >= m->naw && n->nhold >= m->nhold && n->nhold > 0);
    T_ASSERT(sbx_nav_mora_ft(n, here()) != 0 && sbx_nav_mora_ft(n, here()) == sbx_nav_mora_ft(m, here()));
    sbx_nav_drop(m);
    m = make(b, NULL, 50, 20, NULL); /* no miles are asked for here */
    write_set(n, &x);
    write_set(m, &y);
    T_ASSERT(same_file(&x, &y));
    T_EQ_INT(sbx_nav_read(buf_slice(&x), &back, TEXT_ENGLISH, err, sizeof err), 0);
    T_EQ_STR(err, "");
    if (back != NULL) {
        buf_free(&y);
        write_set(back, &y);
        T_ASSERT(same_file(&x, &y));
        sbx_nav_get_about(back, &a);
        T_EQ_STR(a.icao, "");
    }
    buf_free(&x);
    buf_free(&y);
    sbx_nav_drop(back);
    sbx_nav_drop(m);
    sbx_nav_drop(n);
    sbx_navb_free(b);
}

/* The same things in any order are the same set. */
static void test_order(void)
{
    buf f[3];
    size_t i, k;
    T_CASE("the order things come in");
    for (k = 0; k < 3; k++) {
        static const size_t step[] = {1, 7, 38}; /* of 39 */
        sbx_navb *b = three_airports();
        const sbx_nav *n;
        for (i = 0; i < 39; i++) {
            size_t j = i * step[k] % 39u;
            char p[8], q[8];
            snprintf(p, sizeof p, "P%02u", (unsigned)j);
            snprintf(q, sizeof q, "P%02u", (unsigned)(j + 1) % 40u);
            add_pt(b, SBX_NV_FIX, p, "ZZ", "", pt((double)(j % 7), (double)(j % 5)));
            add_airway(b, j % 2 ? "ODD" : "EVEN", p, q, (int)(j % 3));
            add_airway(b, "ALL", p, q, 0);
        }
        n = make(b, "ZZAA", 0, 0, NULL);
        write_set(n, &f[k]);
        sbx_nav_drop(n);
        sbx_navb_free(b);
    }
    T_ASSERT(same_file(&f[0], &f[1]));
    T_ASSERT(same_file(&f[0], &f[2]));
    for (k = 0; k < 3; k++)
        buf_free(&f[k]);
}

/* More than a file can have: it is cut smaller, and says so. All of it cannot be cut smaller. */
static void test_large(void)
{
    enum { POINTS = 900000 };
    sbx_navb *b = sbx_navb_new();
    sbx_issues is;
    const sbx_nav *n;
    sbx_nav_about a;
    sbx_navb_cut cut;
    char id[8], want[300], err[300] = "";
    size_t i;
    unsigned x = 1;
    T_CASE("too much");
    add_pt(b, SBX_NV_AIRPORT, "ZZAA", "ZZ", "", pt(50, 10));
    for (i = 0; i < POINTS; i++) {
        sbx_nav_pt p;
        memset(&p, 0, sizeof p);
        x = x * 1103515245u + 12345u;
        snprintf(p.id, sizeof p.id, "%c%c%c%c%c", 'A' + (int)(i % 26), 'A' + (int)(i / 26 % 26), 'A' + (int)(i / 676 % 26), 'A' + (int)(i / 17576 % 26), 'A' + (int)(x >> 16) % 26);
        memcpy(p.region, "ZZ", 3);
        p.kind = SBX_NV_FIX;
        p.pos = pt(50 + (double)((x >> 8) % 20000u) / 1000 - 10, 10 + (double)(i % 30011) / 1000 - 15);
        if (sbx_navb_point(b, &p) != 0)
            t_fail(__FILE__, __LINE__, "point %u", (unsigned)i);
        if (i % 2 == 1) {
            sbx_navb_ref r = named(SBX_NV_FIX, p.id, "ZZ", ""), q = r;
            q.id[0] = 'A'; /* mostly none */
            snprintf(id, sizeof id, "W%u", (unsigned)i / 40u);
            if (sbx_navb_airway(b, id, &q, &r, 0, 0, 0) != 0)
                t_fail(__FILE__, __LINE__, "piece %u", (unsigned)i);
        }
    }
    sbx_issues_init(&is);
    n = make(b, "ZZAA", 0, 0, &is);
    check_set(n);
    sbx_nav_get_about(n, &a);
    T_ASSERT(a.radius_nm >= 400 && a.radius_nm < 600 && a.apt_nm < 600);
    T_ASSERT(a.points > 100000);
    snprintf(want, sizeof want, TE(sweatbox_nav_smaller), a.radius_nm, a.apt_nm);
    T_EQ_INT(is.n, 1);
    T_ASSERT(was_said(&is, want));
    sbx_issues_free(&is);
    sbx_nav_drop(n);
    memset(&cut, 0, sizeof cut);
    T_EQ_INT(sbx_navb_make(b, &cut, &n, NULL, TEXT_ENGLISH, err, sizeof err), -1);
    T_EQ_STR(err, TE(sweatbox_nav_too_much));
    T_ASSERT(n == NULL);
    sbx_navb_free(b);
}

static void test_keep(void)
{
    const sbx_nav *n = nav_world(), *m = sbx_nav_keep(n);
    T_CASE("references");
    T_ASSERT(n != NULL && m == n);
    sbx_nav_drop(n);
    T_EQ_STR(sbx_nav_point(m, sbx_nav_find(m, "XDB", here(), NULL, 0))->name, "XANDUB");
    sbx_nav_drop(m); /* the sanitizers say so if one was too many or too few */
    sbx_nav_drop(NULL);
    T_ASSERT(sbx_nav_keep(NULL) == NULL);
}

/* ---- the file ---------------------------------------------------------------------------------------------------- */

/* CRC-32 bit by bit, apart from the code that is tested; put at the end, with the length put right. */
static void seal(unsigned char *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    size_t i;
    int k;
    for (i = 0; i < 4; i++)
        p[12 + i] = (unsigned char)(n >> (8 * i) & 0xFF);
    for (i = 0; i < n - 4; i++) {
        c ^= p[i];
        for (k = 0; k < 8; k++)
            c = c >> 1 ^ (c & 1u ? 0xEDB88320u : 0u);
    }
    for (i = 0; i < 4; i++)
        p[n - 4 + i] = (unsigned char)(~c >> (8 * i) & 0xFF);
}

static int read_bytes(const void *p, size_t n, const sbx_nav **out, char *err, size_t cap)
{
    /* memory of just that size: a byte too many is seen by the sanitizers */
    char *copy = malloc(n + (n == 0));
    int rc;
    if (n > 0)
        memcpy(copy, p, n);
    rc = sbx_nav_read(slice_make(copy, n), out, TEXT_ENGLISH, err, cap);
    free(copy);
    return rc;
}

static void test_file(void)
{
    const sbx_nav *n = nav_world(), *m = NULL;
    sbx_nav_about a, c;
    buf x, y;
    char err[300];
    size_t i;
    T_CASE("the file, there and back");
    write_set(n, &x);
    T_EQ_INT(sbx_nav_is_file(buf_slice(&x)), 1);
    T_EQ_INT(read_bytes(x.p, x.len, &m, err, sizeof err), 0);
    if (m == NULL)
        return;
    check_set(m);
    write_set(m, &y);
    T_ASSERT(same_file(&x, &y));
    /* the same set, number by number */
    T_EQ_INT(m->npt, n->npt);
    T_ASSERT(m->npt == n->npt && memcmp(m->pt, n->pt, n->npt * sizeof *n->pt) == 0);
    T_EQ_INT(m->nleg, n->nleg);
    T_ASSERT(m->nleg == n->nleg && memcmp(m->leg, n->leg, n->nleg * sizeof *n->leg) == 0);
    T_ASSERT(m->nwp == n->nwp && memcmp(m->wp, n->wp, n->nwp * sizeof *n->wp) == 0);
    T_ASSERT(m->nhold == n->nhold && memcmp(m->hold, n->hold, n->nhold * sizeof *n->hold) == 0);
    for (i = 0; i < n->nrt; i++)
        T_ASSERT(nav_route_cmp(&n->rt[i], &m->rt[i]) == 0 && n->rt[i].nleg == m->rt[i].nleg);
    /* only the head */
    sbx_nav_get_about(n, &a);
    T_EQ_INT(sbx_nav_peek(buf_slice(&x), &c), 0);
    T_ASSERT(memcmp(&a, &c, sizeof a) == 0);
    T_EQ_INT(sbx_nav_peek(slice_make(x.p, 120), &c), 0); /* the beginning of the file is enough */
    T_EQ_STR(c.source, "made up");
    for (i = 0; i < 60; i++)
        T_EQ_INT(sbx_nav_peek(slice_make(x.p, i), &c), -1);
    /* behind something else, and where there is no room */
    buf_reset(&y);
    buf_puts(&y, "before");
    T_EQ_INT(sbx_nav_write(n, &y), 0);
    T_ASSERT(y.len == x.len + 6 && memcmp(y.p + 6, x.p, x.len) == 0);
    buf_free(&y);
    buf_init(&y, 1000);
    buf_puts(&y, "before");
    T_EQ_INT(sbx_nav_write(n, &y), SBX_TOO_LARGE);
    T_ASSERT(y.len == 6 && y.err);
    buf_free(&y);
    buf_free(&x);
    sbx_nav_drop(n);
    sbx_nav_drop(m);
}

/* Where a section begins: at its name. 0: it is not there. */
static size_t section_at(const buf *b, const char *name)
{
    size_t at = 16;
    while (at + 8 < b->len - 4) {
        const unsigned char *p = (const unsigned char *)b->p + at;
        if (memcmp(p, name, 4) == 0)
            return at;
        at += 8u + (p[4] | (size_t)p[5] << 8 | (size_t)p[6] << 16 | (size_t)p[7] << 24);
    }
    return 0;
}

static void refused(const buf *b, const char *want, int line)
{
    const sbx_nav *n = NULL;
    char err[300] = "";
    t_checks++;
    if (read_bytes(b->p, b->len, &n, err, sizeof err) == 0 || strcmp(err, want) != 0)
        t_fail(__FILE__, line, "\"%s\", want \"%s\"", err, want);
    sbx_nav_drop(n);
}

static void test_reasons(void)
{
    const sbx_nav *n = nav_world(), *m = NULL;
    char err[300];
    buf x, y;
    size_t at;
    T_CASE("why a file is not read");
    write_set(n, &x);
    buf_init(&y, 2u * SBX_NAV_FILE_MAX);
#define AGAIN() (buf_reset(&y), buf_put(&y, x.p, x.len))
#define SEAL() seal((unsigned char *)y.p, y.len)
    buf_puts(&y, "{\"format\": \"openfsd airport\"}");
    refused(&y, TE(sweatbox_nav_not_nav), __LINE__);
    buf_reset(&y);
    refused(&y, TE(sweatbox_nav_not_nav), __LINE__);
    AGAIN();
    y.p[5] = '\n'; /* a transfer as text */
    refused(&y, TE(sweatbox_nav_not_nav), __LINE__);
    AGAIN();
    y.p[8] = 2;
    SEAL();
    refused(&y, TE(sweatbox_nav_newer), __LINE__);
    AGAIN();
    y.p[200] ^= 1;
    refused(&y, TE(sweatbox_nav_damaged), __LINE__);
    AGAIN();
    buf_putc(&y, 0);
    refused(&y, TE(sweatbox_nav_damaged), __LINE__);
    AGAIN();
    y.len -= 20;
    refused(&y, TE(sweatbox_nav_not_complete), __LINE__);
    AGAIN();
    while (y.len <= SBX_NAV_FILE_MAX)
        buf_put(&y, x.p, x.len);
    snprintf(err, sizeof err, TE(sweatbox_nav_too_large), SBX_NAV_FILE_MAX / 1024u);
    refused(&y, err, __LINE__);
    /* the checksum is right, but not what is in it: each section has its own reason */
#define SPOIL(name, off, value, want)                      \
    do {                                                   \
        AGAIN();                                           \
        at = section_at(&y, name);                         \
        T_ASSERT(at > 0);                                  \
        y.p[at + (off)] = (char)(value);                   \
        SEAL();                                            \
        refused(&y, want, __LINE__);                       \
    } while (0)
    SPOIL("ABOU", 8, 60, TE(sweatbox_nav_damaged));
    SPOIL("CODE", 9, 9, TE(sweatbox_nav_damaged));
    SPOIL("POIN", 8, 1, TE(sweatbox_nav_wrong_points));
    SPOIL("AIRW", 8, 1, TE(sweatbox_nav_wrong_airways));
    SPOIL("ROUT", 11, 0x3F, TE(sweatbox_nav_wrong_routes));
    SPOIL("HOLD", 9, 0x7F, TE(sweatbox_nav_wrong_holds));
    SPOIL("MORA", 10, 0, TE(sweatbox_nav_wrong_altitudes));
    SPOIL("HOLD", 0, 'X', TE(sweatbox_nav_damaged));  /* a section is missing */
    AGAIN();
    memcpy(y.p + section_at(&y, "HOLD"), "ROUT", 4);   /* or there twice */
    SEAL();
    refused(&y, TE(sweatbox_nav_damaged), __LINE__);
    /* what a newer openfsd adds is passed over */
    AGAIN();
    y.len -= 4;
    buf_put(&y, "NEW1\x03\0\0\0abc", 11);
    buf_put(&y, "NEW2\0\0\0\0", 8);
    buf_put(&y, "crc.", 4);
    SEAL();
    T_EQ_INT(read_bytes(y.p, y.len, &m, err, sizeof err), 0);
    buf_reset(&y);
    T_EQ_INT(m != NULL ? sbx_nav_write(m, &y) : -1, 0);
    T_ASSERT(same_file(&x, &y));
    sbx_nav_drop(m);
    /* without minimum altitudes it is whole, too */
    AGAIN();
    at = section_at(&y, "MORA");
    y.len = at + 4;
    SEAL();
    T_EQ_INT(read_bytes(y.p, y.len, &m, err, sizeof err), 0);
    T_ASSERT(m != NULL && sbx_nav_mora_ft(m, here()) == 0);
    sbx_nav_drop(m);
#undef AGAIN
#undef SEAL
#undef SPOIL
    buf_free(&x);
    buf_free(&y);
    sbx_nav_drop(n);
}

static void test_truncated(void)
{
    const sbx_nav *n = nav_world(), *m;
    buf x, y;
    char err[300];
    size_t i;
    unsigned read = 0, silent = 0;
    T_CASE("a file cut off at every byte");
    write_set(n, &x);
    buf_init(&y, SBX_NAV_FILE_MAX);
    for (i = 0; i < x.len; i++) {
        err[0] = '\0';
        read += read_bytes(x.p, i, &m, err, sizeof err) == 0;
        silent += err[0] == '\0' || m != NULL;
        if (i < 24)
            continue;
        buf_reset(&y); /* and as a file that says it is whole */
        buf_put(&y, x.p, i);
        seal((unsigned char *)y.p, y.len);
        read += read_bytes(y.p, y.len, &m, err, sizeof err) == 0 && i != section_at(&x, "MORA") + 4;
        sbx_nav_drop(m);
    }
    T_EQ_INT(read, 0);
    T_EQ_INT(silent, 0);
    buf_free(&x);
    buf_free(&y);
    sbx_nav_drop(n);
}

/* Any bytes changed, with the checksum put right: it is refused, or it is a set like every other. */
static void test_corrupt(void)
{
    const sbx_nav *n = nav_world(), *m;
    buf x, y, z;
    char err[300];
    unsigned round, taken = 0, rnd = 4711;
    T_CASE("a file with other bytes");
    write_set(n, &x);
    buf_init(&y, SBX_NAV_FILE_MAX);
    for (round = 0; round < 6000; round++) {
        unsigned k, times;
        buf_reset(&y);
        buf_put(&y, x.p, x.len);
        rnd = rnd * 1103515245u + 12345u;
        times = 1u + (rnd >> 16) % 3u;
        for (k = 0; k < times; k++) {
            size_t at;
            rnd = rnd * 1103515245u + 12345u;
            at = 16u + (rnd >> 8) % (y.len - 20u);
            rnd = rnd * 1103515245u + 12345u;
            y.p[at] = (char)(rnd >> 28 < 8 ? (unsigned char)y.p[at] ^ 1u << (rnd >> 16 & 7u) : rnd >> 20 & 0xFFu);
        }
        seal((unsigned char *)y.p, y.len);
        err[0] = '\0';
        if (read_bytes(y.p, y.len, &m, err, sizeof err) != 0) {
            T_ASSERT(m == NULL && err[0] != '\0');
            continue;
        }
        taken++;
        check_set(m);
        write_set(m, &z);
        buf_reset(&y);
        sbx_nav_drop(m);
        T_EQ_INT(read_bytes(z.p, z.len, &m, err, sizeof err), 0);
        T_EQ_INT(m != NULL ? sbx_nav_write(m, &y) : -1, 0);
        T_ASSERT(same_file(&y, &z));
        sbx_nav_drop(m);
        buf_free(&z);
    }
    T_ASSERT(taken > 300); /* so that the test does see sets */
    buf_free(&x);
    buf_free(&y);
    sbx_nav_drop(n);
}

void suite_sbx_nav(void)
{
    const sbx_nav *n = nav_world();
    T_ASSERT(n != NULL);
    if (n == NULL)
        return;
    test_world(n);
    test_geometry(n);
    test_find(n);
    test_place(n);
    test_around(n);
    test_complete(n);
    test_airways(n);
    test_routes(n);
    test_holds(n);
    sbx_nav_drop(n);
    test_apt();
    test_airway_nets();
    test_mora_edges();
    test_names();
    test_neighbours();
    test_missing();
    test_other_runway();
    test_mend();
    test_odd();
    test_cut();
    test_order();
    test_whole();
    test_large();
    test_keep();
    test_file();
    test_reasons();
    test_truncated();
    test_corrupt();
}
