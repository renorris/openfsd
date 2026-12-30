/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Whole flights by their flight plan (sweatbox/fms.h), and back onto it: with nobody
 * saying anything from the take-off to the landing, also at another airport; then led
 * away from the route in every way there is, and "on course". It joins ahead, leaves
 * out nothing that it has not passed, and finishes the flight. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "fms_fly.h"
#include "nav_world.h"
#include "suites.h"

static fms_answer said;

#define DOES(call)                                                                                 \
    do {                                                                                           \
        memset(&said, 0, sizeof said);                                                             \
        t_checks++;                                                                                \
        if ((call) != 0)                                                                           \
            t_fail(__FILE__, __LINE__, "%s: %s", #call, said.err);                                 \
    } while (0)


/* The world of nav_world.h, and one more arrival to XXDB, as some airports have them: from BANOR to DB521, there outbound
 * "until told", and behind that the way back to NOLDA. */
static const sbx_nav *world_with_vectors(void)
{
    sbx_navb *b = sbx_navb_new();
    const sbx_nav *n = NULL;
    sbx_navb_cut cut;
    sbx_navb_leg l[4];
    static const char *const FIX[] = {"BANOR", "DB521", "DB521", "NOLDA"};
    static const int TERM[] = {SBX_PT_IF, SBX_PT_TF, SBX_PT_FM, SBX_PT_CF};
    char err[300];
    size_t i;
    int bad;
    memset(l, 0, sizeof l);
    for (i = 0; i < 4; i++) {
        l[i].leg.term = (unsigned char)TERM[i];
        l[i].leg.theta = l[i].leg.rho = l[i].leg.course = l[i].leg.dist = -1;
        snprintf(l[i].fix.id, sizeof l[i].fix.id, "%s", FIX[i]);
        snprintf(l[i].fix.region, sizeof l[i].fix.region, "XX");
        snprintf(l[i].fix.apt, sizeof l[i].fix.apt, "%s", i > 0 ? "XXDB" : "");
        l[i].fix.kind = SBX_NV_FIX;
    }
    l[2].leg.course = 60;
    l[3].leg.course = 240;
    bad = nav_world_fill(b) != 0 || sbx_navb_route(b, "XXDB", SBX_NP_STAR, "PELI3T", SBX_NR_COMMON, "28L", "", '\0', l, 4) != 0;
    memset(&cut, 0, sizeof cut);
    cut.icao = "XXDB";
    bad = bad || sbx_navb_make(b, &cut, &n, NULL, TEXT_ENGLISH, err, sizeof err) != 0;
    T_ASSERT(!bad);
    sbx_navb_free(b);
    return n;
}

/* The session is at XXFA, 320 miles from XXDB: the same runways there, but higher, and the same navigation data. XXDB is
 * the other airport then, with everything it has for an arrival. */
static sbx_sim *far_world(void)
{
    sbx_sim_config cfg;
    sbx_sim *s;
    sbx_apt a;
    const sbx_nav *n = nav_world();
    sbx_pt from, to;
    uint32_t i;
    size_t k, j;
    buf text;
    char err[200] = "";
    from.lat = NAV_WORLD_LAT;
    from.lon = NAV_WORLD_LON;
    i = sbx_nav_find(n, "XXFA", from, NULL, 1u << SBX_NV_AIRPORT);
    T_ASSERT(i != SBX_NAV_NONE);
    to = i != SBX_NAV_NONE ? sbx_nav_point(n, i)->pos : from;
    T_EQ_INT(nav_world_apt(&a), 0);
    snprintf(a.icao, sizeof a.icao, "XXFA");
    a.field_ft = 900;
    for (k = 0; k < a.ns; k++)
        for (j = 0; j < a.s[k].npt; j++)
            a.s[k].pt[j] = sbx_offset(to, sbx_bearing(from, a.s[k].pt[j]), sbx_dist_nm(from, a.s[k].pt[j]));
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = 5;
    cfg.say = play_hear;
    s = sbx_sim_new(&cfg);
    buf_init(&text, SBX_FILE_MAX);
    T_EQ_INT(sbx_airport_write(&a, &text), 0);
    T_EQ_INT(sbx_sim_set_airport_file(s, buf_slice(&text), err, sizeof err), 0);
    T_EQ_STR(err, "");
    buf_free(&text);
    sbx_apt_free(&a);
    sbx_sim_set_nav(s, n, "world.nav");
    sbx_nav_drop(n);
    play_heard[0] = '\0';
    sbx_check_init(&play_check);
    return s;
}

/* On the runway, ready to take off. */
static ac *lined_up(sbx_sim *s, const char *type, const char *rw)
{
    ac *c = fly_ac(s, type, sbx_offset(s->f->g.pl.o, 0, 1), 5000, 0, 0);
    rwview v;
    T_EQ_INT(rw_find(&s->f->g, rw, &v), 0);
    c->pub.on_ground = 1;
    ac_place(s, c, sbx_from_xy(&s->f->g.pl, rw_at(&v, v.thr + 50.0, 0.0)), sim_field(s), v.course, 0);
    c->surf = c->rw_surf = v.surf;
    c->rw_end = v.end;
    c->pub.st = SBX_ST_POSITION;
    c->hold_alt = 0;
    ac_refresh(s, c);
    return c;
}

static ac *in_the_air(sbx_sim *s, const char *type, const char *fix, double brg, double nm, double alt, double hdg)
{
    return fly_ac(s, type, sbx_offset(fly_pt(s, fix).pos, brg, nm), alt, hdg, alt < 10000 ? 240 : 400);
}

/* How often a sentence was said. */
static unsigned times_heard(const char *t)
{
    const char *p = play_heard;
    unsigned n = 0;
    while (*p != '\0') {
        const char *e = strchr(p, '\n');
        size_t len = e != NULL ? (size_t)(e - p) : strlen(p);
        char one[400];
        snprintf(one, sizeof one, "%.*s", (int)len, p);
        n += (unsigned)(play_like(one, t) != 0);
        p += len + (e != NULL);
    }
    return n;
}

/* Steps until the aircraft is gone, waits, or the time is over. It never turns round and round without a hold. */
enum { E_TIME = 0, E_GONE, E_HOLDS, E_WAITS, E_LANDED, E_HEADING };
static int fly_on(sbx_sim *s, uint32_t id, double secs, int until_waits)
{
    double t, turned = 0.0;
    for (t = 0.0; t < secs; t += DT) {
        const ac *c = sim_get(s, id);
        double hdg = c->pub.hdg;
        play_step(s);
        c = sim_get(s, id);
        if (c == NULL)
            return E_GONE;
        if (c->pub.on_ground) {
            if (c->pub.st == SBX_ST_LANDING)
                return E_LANDED;
            continue;
        }
        if (c->nav == NAV_FMS && c->man == MAN_NONE && !(c->plan != NULL && (size_t)c->fms.leg < c->plan->n &&
            (fleg_is_hold(&c->plan->v[c->fms.leg]) || c->plan->v[c->fms.leg].d.term == SBX_PT_PI))) {
            turned = turned * 0.9991 + sbx_angle(hdg, c->pub.hdg); /* half of it is forgotten in 150 seconds */
            if (fabs(turned) > 340.0) {
                t_fail(__FILE__, __LINE__, "%s turns round and round at %.0f s, leg %d", c->pub.callsign, s->st.ms / 1000.0, c->fms.leg);
                return E_TIME;
            }
        } else
            turned = 0.0;
        if (until_waits && c->fms.hold_n >= 2)
            return E_HOLDS;
        if (until_waits && c->nav == NAV_FMS && (c->fms.told & FTOLD_WAITS))
            return E_WAITS;
        if (until_waits && c->nav == NAV_HEADING && c->pub.st == SBX_ST_FLYING)
            return E_HEADING;
    }
    return E_TIME;
}

/* The fixes that it flies to, in order: "DB401 DB402 LUMIX". */
static int follow(sbx_sim *s, uint32_t id, double secs, char *out, size_t cap)
{
    double t;
    char last[16] = "";
    size_t n = 0;
    out[0] = '\0';
    for (t = 0.0; t < secs; t += DT) {
        const ac *c = sim_get(s, id);
        char z[16] = "";
        if (c->nav == NAV_FMS && (size_t)c->fms.leg < c->plan->n && fleg_ends_at_fix(&c->plan->v[c->fms.leg]))
            fleg_name(&c->plan->v[c->fms.leg], z, sizeof z);
        if (z[0] != '\0' && strcmp(z, last) != 0 && n + strlen(z) + 2u < cap) {
            n += (size_t)snprintf(out + n, cap - n, "%s%s", n > 0 ? " " : "", z);
            snprintf(last, sizeof last, "%s", z);
        }
        play_step(s);
        c = sim_get(s, id);
        if (c == NULL)
            return E_GONE;
        if (c->pub.on_ground && c->pub.st == SBX_ST_LANDING)
            return E_LANDED;
        if (c->fms.hold_n >= 2)
            return E_HOLDS;
    }
    return E_TIME;
}

static void twin(sbx_sim *s, int far, const char *what);

/* ---- the whole plan, and nobody says anything ---------------------------------------------- */

static void whole_flights(void)
{
    static const struct {
        const char *type, *rw, *route, *ends; /* the last fixes before the runway */
    } T[] = {
        {"A320", "28L", "ROSDI ROSD1N XXDB", "ROSDI DB531 NOLDA"},   /* another ROSDI is nearer to where it takes off */
        {"B744", "28L", "ROSDI XXDB", "ROSDI DB531 NOLDA"},          /* it takes the arrival that begins there */
        {"A320", "10R", "BANOR BANO2K XXDB", "BANOR DB521 GERPA CI28R FF28R"}, /* that one ends with vectors, and nobody gives any */
        {"DH8D", "16", "VELBO X7 BRV TEVKA LUMI2R XXDB", "TEVKA DB501 DB502"},
        {"B738", "34", "OSTIM X21 XDB XXDB", "OSTIM XDB"},           /* no arrival at all */
        {"C172", "28R", "ROSDI XXDB", "ROSDI DB531 NOLDA"},
    };
    char flew[600];
    size_t i;
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        sbx_sim *s = far_world();
        ac *c = lined_up(s, T[i].type, T[i].rw);
        uint32_t id = c->pub.id;
        double ends;
        DOES(fms_route(s, c, T[i].route, "XXFA", NULL, &said));
        T_EQ_STR(c->plan->arr, "XXDB");
        T_ASSERT(c->plan->app[0] != '\0'); /* chosen by itself */
        T_EQ_INT(c->fms.cleared, 0);
        DOES(fms_as_filed(s, c, &said));
        OK(id, "cto");
        T_EQ_INT(follow(s, id, 5 * 3600.0, flew, sizeof flew), E_GONE);
        ends = strstr(flew, T[i].ends) != NULL;
        t_checks++;
        if (ends == 0.0)
            t_fail(__FILE__, __LINE__, "%s %s: flew \"%s\"", T[i].type, T[i].route, flew);
        T_EQ_INT((long long)times_heard(play_text(TE(sweatbox_notice_landed_elsewhere), "XXDB")), 1);
        T_EQ_INT((long long)times_heard(TE(sweatbox_notice_left_area)), 0);
        sbx_sim_free(s);
    }
}

/* An arrival with "outbound until told" in it: nobody tells it there, so it flies on. */
static void nobody_there(void)
{
    sbx_sim *s = far_world();
    const sbx_nav *n = world_with_vectors();
    char flew[300];
    ac *c;
    uint32_t id;
    sbx_sim_set_nav(s, n, "world.nav");
    sbx_nav_drop(n);
    c = lined_up(s, "A320", "28L");
    id = c->pub.id;
    DOES(fms_route(s, c, "PELIX BANOR PELI3T XXDB", "XXFA", NULL, &said));
    DOES(fms_as_filed(s, c, &said));
    OK(id, "cto");
    T_EQ_INT(follow(s, id, 3 * 3600.0, flew, sizeof flew), E_GONE);
    T_ASSERT(strstr(flew, "BANOR DB521 NOLDA CI28L") != NULL);
    T_EQ_INT((long long)times_heard(TE(sweatbox_fmsreport_vectors)), 0);
    T_EQ_INT((long long)times_heard(play_text(TE(sweatbox_notice_landed_elsewhere), "XXDB")), 1);
    sbx_sim_free(s);
}

/* The other airport is lower than the session's: down to its ground, and a session that is saved there can be opened. */
static void lower_there(void)
{
    sbx_sim *s = far_world();
    ac *c = lined_up(s, "A320", "28L");
    uint32_t id = c->pub.id;
    double low = 1e9;
    DOES(fms_route(s, c, "ROSDI ROSD1N XXDB", "XXFA", NULL, &said));
    DOES(fms_as_filed(s, c, &said));
    OK(id, "cto");
    while ((c = sim_get(s, id)) != NULL && s->st.ms < 3u * 3600000u) {
        if (low > 700.0 && c->pub.alt_ft < 700.0 && s->st.ms > 600000u) {
            low = c->pub.alt_ft;
            twin(s, 1, "below the session's airport");
            continue;
        }
        low = s->st.ms > 600000u ? fmin(low, c->pub.alt_ft) : low;
        play_step(s);
    }
    T_ASSERT(c == NULL && low < NAV_WORLD_ELEV + 120.0);
    sbx_sim_free(s);
}

/* From here: a departure, airways, and an airport without approaches in the data, or none at all. */
static void whole_departures(void)
{
    char flew[600];
    sbx_sim *s = fly_world();
    ac *c = lined_up(s, "A320", "28L");
    uint32_t id = c->pub.id;
    DOES(fms_route(s, c, "LUMI1A.LUMIX UX14 BANOR PELIX", "XXDB", "XXFA", &said));
    T_ASSERT(play_like(said.note, play_text(TE(sweatbox_fms_no_landing), "XXFA")));
    DOES(fms_as_filed(s, c, &said));
    OK(id, "cto");
    T_EQ_INT(follow(s, id, 3 * 3600.0, flew, sizeof flew), E_GONE);
    T_EQ_STR(flew, "DB401 DB402 DB403 LUMIX CAV BANOR PELIX XXFA");
    T_EQ_INT((long long)times_heard(play_text(TE(sweatbox_notice_landed_elsewhere), "XXFA")), 1);
    /* the data does not have it: said once, and the flight ends when it is far away */
    play_heard[0] = '\0';
    c = lined_up(s, "A320", "28L");
    id = c->pub.id;
    DOES(fms_route(s, c, "LUMI1A.LUMIX SOKRA", "XXDB", "YYLO", &said));
    T_ASSERT(play_like(said.note, play_text(TE(sweatbox_fms_no_destination), "YYLO")));
    DOES(fms_as_filed(s, c, &said));
    OK(id, "cto");
    T_EQ_INT(follow(s, id, 3 * 3600.0, flew, sizeof flew), E_GONE);
    T_EQ_STR(flew, "DB401 DB402 DB403 LUMIX SOKRA");
    T_EQ_INT((long long)times_heard(TE(sweatbox_notice_left_area)), 1);
    /* no departure is filed, and none leads to where the route begins: along the runway to a safe height, then to the first
     * point ahead */
    c = lined_up(s, "A320", "10L");
    id = c->pub.id;
    DOES(fms_route(s, c, "PELIX", "XXDB", "YYLO", &said));
    OK(id, "cto");
    UNTIL(id, SBX_ST_DEPARTING, 120);
    PLAY_WHILE(sim_get(s, id)->fms.how != FHOW_DIRECT && sim_get(s, id)->pub.alt_ft < 4000.0, 600) {
        T_ASSERT(fabs(sbx_angle(sim_get(s, id)->pub.hdg, 95.0)) < 2.0);
        play_step(s);
    }
    T_ASSERT(sim_get(s, id)->pub.alt_ft < sim_field(s) + 1800.0);
    T_ASSERT(sim_get(s, id)->pub.alt_ft > sim_field(s) + 900.0);
    T_EQ_STR(sim_get(s, id)->plan->v[sim_get(s, id)->fms.leg].fix.id, "PELIX");
    sbx_sim_free(s);
}

/* A take-off with a heading: that, until "on course". */
static void take_off_heading(void)
{
    sbx_sim *s = fly_world();
    ac *c = lined_up(s, "A320", "28L");
    uint32_t id = c->pub.id;
    char at[12];
    DOES(fms_route(s, c, "LUMI1A.LUMIX UX14 BANOR", "XXDB", "YYLO", &said));
    OK(id, "cto 200");
    play_run(s, 400);
    c = sim_get(s, id);
    T_ASSERT(c->nav == NAV_HEADING && c->told_hdg);
    T_ASSERT(fabs(sbx_angle(c->pub.hdg, 200.0 + NAV_WORLD_VAR)) < 1.0);
    T_ASSERT(c->plan != NULL);
    T_EQ_INT(fms_would_join(s, c, at), 1);
    DOES(fms_rejoin(s, c, NULL, &said));
    T_EQ_STR(said.joins, at);
    T_EQ_INT(c->told_hdg, 0);
    T_EQ_INT(c->nav, NAV_FMS);
    sbx_sim_free(s);
}

/* A departure that ends with vectors, and nobody gives any: after three minutes it goes on by itself. */
static void no_vectors(void)
{
    sbx_sim *s = fly_world();
    ac *c = lined_up(s, "A320", "28L");
    uint32_t id = c->pub.id;
    double t = 0.0;
    DOES(fms_route(s, c, "VELB1V.ROSDI VELBO", "XXDB", "YYLO", &said));
    OK(id, "cto");
    T_EQ_INT(fly_on(s, id, 900, 1), E_WAITS);
    T_EQ_INT((long long)times_heard(play_text(TE(sweatbox_fmsreport_on_course), "")), 0);
    while ((sim_get(s, id)->fms.told & FTOLD_WAITS) && t < 400.0) {
        play_step(s);
        t += DT;
    }
    T_ASSERT(t > 170.0 && t < 190.0);
    T_EQ_INT((long long)times_heard(TE(sweatbox_fmsreport_on_course)), 1);
    c = sim_get(s, id);
    T_EQ_INT(c->nav, NAV_FMS);
    T_ASSERT(fleg_ends_at_fix(&c->plan->v[c->fms.leg]));
    sbx_sim_free(s);
    /* a new route while it waits: those vectors were published, nobody told it to fly on like that */
    s = fly_world();
    c = lined_up(s, "A320", "28L");
    id = c->pub.id;
    DOES(fms_route(s, c, "VELB1V.ROSDI VELBO", "XXDB", "YYLO", &said));
    OK(id, "cto");
    T_EQ_INT(fly_on(s, id, 900, 1), E_WAITS);
    c = sim_get(s, id);
    T_EQ_INT(fms_file(s, c, "VELB1V.ROSDI ROSDI VELBO", "XXDB", "YYLO", &said), 1);
    T_ASSERT(c->nav == NAV_FMS && fleg_ends_at_fix(&c->plan->v[c->fms.leg]));
    T_EQ_STR(said.joins, c->plan->v[c->fms.leg].fix.id);
    T_ASSERT(fly_on(s, id, 3 * 3600, 0) != E_TIME);
    sbx_sim_free(s);
}

/* ---- arrivals here that nobody clears for an approach ------------------------------------------ */

static void not_cleared(void)
{
    sbx_sim *s = fly_world();
    char at[12];
    ac *c = in_the_air(s, "A320", "LUMIX", 290, 30, 15000, 110);
    uint32_t id = c->pub.id;
    unsigned n;
    /* the arrival ends at a fix, and nothing is published behind it: it holds there, and says so once */
    DOES(fms_route(s, c, "LUMIX LUMI2R XXDB", NULL, NULL, &said));
    DOES(fms_as_filed(s, c, &said));
    T_EQ_STR(c->plan->app, "");
    T_EQ_INT(fly_on(s, id, 3600, 1), E_HOLDS);
    n = times_heard(TE(sweatbox_fmsreport_no_approach));
    T_EQ_INT((long long)n, 1);
    play_run(s, 1800);
    c = sim_get(s, id);
    T_EQ_INT(c->nav, NAV_FMS);
    T_ASSERT(c->fms.hold_n > 3);
    T_EQ_INT((long long)times_heard(TE(sweatbox_fmsreport_no_approach)), 1);
    /* "on course" has nowhere to go then, and says why; an approach ends the hold */
    T_EQ_INT(fms_would_join(s, c, at), 0);
    memset(&said, 0, sizeof said);
    T_EQ_INT(fms_rejoin(s, c, NULL, &said), -1);
    T_ASSERT(play_like(said.err, TE(sweatbox_fms_needs_approach)));
    DOES(fms_approach(s, c, "28L", NULL, 1, &said));
    T_EQ_INT(fly_on(s, id, 3600, 0), E_LANDED);
    sbx_sim_free(s);
    /* one that ends with a heading for vectors: that one, said once */
    s = fly_world();
    c = in_the_air(s, "A320", "BANOR", 60, 30, 12000, 240);
    id = c->pub.id;
    DOES(fms_route(s, c, "BANOR BANO2K XXDB", NULL, NULL, &said));
    DOES(fms_as_filed(s, c, &said));
    T_EQ_INT(fly_on(s, id, 3600, 1), E_WAITS);
    play_run(s, 600);
    c = sim_get(s, id);
    T_ASSERT(c != NULL && fabs(sbx_angle(c->pub.hdg, 240.0 + NAV_WORLD_VAR)) < 6.0);
    T_EQ_INT((long long)times_heard(TE(sweatbox_fmsreport_vectors)), 1);
    sbx_sim_free(s);
}

/* ---- on course ----------------------------------------------------------------------------- */

/* The rule by itself, on a route due north with fixes at 30, 55, 85 and 115 miles. */
static void the_rule(void)
{
    static const struct {
        double brg, nm;      /* from the first point */
        double hdg;
        int from, leg;
    } T[] = {
        {0, 10, 360, 0, 1},          /* on it */
        {0, 40, 360, 0, 2},          /* the first one is behind it */
        {15.3, 29.9, 272, 1, 1},     /* 8 miles beside the fix at 30, just before it: there and back is less than the leg to the next */
        {20, 40, 360, 1, 2},         /* past it: never back */
        {45, 200, 360, 0, -1},       /* past all of it: nothing is ahead */
        {90, 300, 270, 0, 0},        /* far away from all of it: from its beginning */
        {200, 90, 360, 0, 0},
        {5, 70, 180, 1, 3},          /* the wrong way round: still ahead */
    };
    sbx_sim *s = fly_world();
    ac *c = fly_ac(s, "DH8D", fly_pt(s, "XDB").pos, 9000, 0, 200);
    sbx_pt o = fly_pt(s, "XDB").pos;
    fdraft d;
    fplan *p;
    size_t i;
    static const double AT[] = {0, 30, 55, 85, 115};
    fdraft_init(&d, NULL);
    for (i = 0; i < 5; i++) {
        char z[8];
        snprintf(z, sizeof z, "FIX%u", (unsigned)i);
        fly_leg(&d, i == 0 ? SBX_PT_IF : SBX_PT_TF, z, sbx_offset(o, 0, AT[i]));
    }
    p = fdraft_plan(s, &d);
    T_ASSERT(p != NULL);
    for (i = 0; p != NULL && i < sizeof T / sizeof T[0]; i++) {
        fjoin j;
        int leg = fms_ahead_of(p, (size_t)T[i].from, sbx_offset(o, T[i].brg, T[i].nm), T[i].hdg, fms_cond(c, 200).r, 0, &j) == 0 ? j.leg : -1;
        t_checks++;
        if (leg != T[i].leg)
            t_fail(__FILE__, __LINE__, "place %u: leg %d, not %d", (unsigned)i, leg, T[i].leg);
    }
    fplan_drop(p);
    sbx_sim_free(s);
}

/* It says that it cannot cross a fix as it is published only when that is so: it is slower by then. */
static void cannot_cross(void)
{
    static const struct {
        double nm;
        int says;
    } T[] = {{84, 0}, {45, 1}};
    size_t i;
    for (i = 0; i < 2; i++) {
        sbx_sim *s = fly_world();
        ac *c = in_the_air(s, "A320", "XDB", 290, T[i].nm, 30000, 110);
        double t = 0.0, alt;
        DOES(fms_route(s, c, "XDB OSTIM", NULL, "YYLO", &said));
        DOES(fms_put(s, c, NULL, -1, &said));
        ac_place(s, c, sbx_offset(fly_pt(s, "XDB").pos, 290, T[i].nm), 30000, 110, air_shown_at(c, 430, 30000));
        c->hold_alt = 30000;
        DOES(fms_direct(s, c, "XDB", -1, &said));
        DOES(fms_cross(s, c, "XDB", 0, SBX_ALT_AT, 7000, SBX_SPD_MOST, 220, &said));
        for (; t < 1800.0 && c->fms.leg == fms_find(c, "XDB"); t += DT)
            play_step(s);
        alt = c->pub.alt_ft;
        T_EQ_INT((long long)times_heard(TE(sweatbox_fmsreport_cannot_cross)), T[i].says);
        T_EQ_INT(fabs(alt - 7000.0) > 150.0, T[i].says);
        sbx_sim_free(s);
    }
    for (i = 0; i < 2; i++) { /* a short flight, that begins its arrival while it still climbs: DB501 is 10,000 to 13,000 */
        sbx_sim *s = fly_world();
        ac *c = in_the_air(s, "B744", "DB501", 290, 10, i ? 2500 : 9000, 110);
        double t = 0.0;
        DOES(fms_route(s, c, "LUMIX LUMI2R/28L XXDB", NULL, NULL, &said));
        ac_place(s, c, sbx_offset(fly_pt(s, "DB501").pos, 290, 10), i ? 2500 : 9000, 110, 300);
        DOES(fms_direct(s, c, "DB501", -1, &said));
        DOES(fms_via(s, c, 1, 12000, &said));
        for (; t < 1200.0 && c->fms.leg <= fms_find(c, "DB501") && c->pub.alt_ft < 13500.0; t += DT)
            play_step(s);
        T_EQ_INT((long long)times_heard(TE(sweatbox_fmsreport_cannot_cross)), i);
        sbx_sim_free(s);
    }
}

static uint32_t dice(uint32_t *seed, uint32_t n)
{
    *seed = *seed * 1664525u + 1013904223u;
    return (*seed >> 12) % n;
}

/* Has it passed the fix of leg i: is it beyond the line through the fix that halves the turn there? > 0: yes; about 0: it is on that line. */
static double passed(const fplan *p, size_t i, sbx_pt at)
{
    double b = sbx_bearing(p->v[i].fix.pos, at), x = 0.0;
    size_t k = i + 1u;
    while (k < p->n && (fleg_is_hold(&p->v[k]) || !fleg_ends_at_fix(&p->v[k])))
        k++;
    if (p->v[i].ends >= 0.0f)
        x += cos((b - (double)p->v[i].ends) * RAD);
    if (k < p->n && !(p->v[i].ends >= 0.0f && fabs(sbx_angle((double)p->v[i].ends, sbx_bearing(p->v[i].fix.pos, p->v[k].fix.pos))) > 150.0)) /* it turns round there */
        x += cos((b - sbx_bearing(p->v[i].fix.pos, p->v[k].fix.pos)) * RAD);
    return x;
}

/* It was put back onto its plan, which it left on leg `from`: what the answer says is where it flies, that is no leg
 * behind it, and what is left out of the route is behind it, or not worth the way there and back. */
static void joined(const ac *c, const char *what, int from, const char *joins, const char *would)
{
    const fplan *p = c->plan;
    char z[16] = "";
    int i = c->fms.leg, first = -1;
    double out = 0.0, back;
    t_checks += 5;
    if (c->nav != NAV_FMS || (size_t)i >= p->n) {
        t_fail(__FILE__, __LINE__, "%s: not on its plan", what);
        return;
    }
    while ((size_t)i + 1u < p->n && !fleg_ends_at_fix(&p->v[i]))
        i++;
    fleg_name(&p->v[i], z, sizeof z);
    if (strcmp(z, joins) != 0)
        t_fail(__FILE__, __LINE__, "%s: says \"%s\", flies to \"%s\"", what, joins, z);
    if (would != NULL && strcmp(would, joins) != 0)
        t_fail(__FILE__, __LINE__, "%s: joins \"%s\", would have joined \"%s\"", what, joins, would);
    if (c->fms.leg < from && p->app_at >= p->n)
        t_fail(__FILE__, __LINE__, "%s: back to leg %d (%s) from %d", what, c->fms.leg, z, from);
    for (i = from; i < c->fms.leg; i++) {
        if (first < 0 && fleg_ends_at_fix(&p->v[i]) && !fleg_is_hold(&p->v[i]) && passed(p, (size_t)i, c->pub.pos) <= 1e-6)
            first = i;
        if (first >= 0)
            out += (double)p->v[i + 1].nm;
    }
    if (first < 0)
        return;
    back = 2.0 * sbx_dist_nm(c->pub.pos, p->v[first].fix.pos) + 2.0 * PI * fms_cond(c, air_tas(c)).r / NM_FT;
    if (out > back + 2.0)
        t_fail(__FILE__, __LINE__, "%s: leaves out %.0f NM from %s on, %.0f NM there and back", what, out, p->v[first].fix.id, back);
}

/* How far a place is from the line between two others; *along: miles from the first one. */
static double beside(sbx_pt a, sbx_pt b, sbx_pt at, double *along)
{
    double leg = sbx_dist_nm(a, b), d = sbx_dist_nm(a, at), t = leg > 0.01 && d > 0.01 ? (sbx_bearing(a, at) - sbx_bearing(a, b)) * RAD : 0.0;
    *along = d * cos(t);
    return *along < 0.0 ? d : *along > leg ? sbx_dist_nm(b, at) : fabs(d * sin(t));
}

static int can_join(const fplan *p, size_t i) { return fleg_ends_at_fix(&p->v[i]) && !fleg_is_hold(&p->v[i]); }

/* Would it come past a part of the route twice: past a later fix on the way to that of leg k, or later once more past where it was?
 * maybe: also when it is so by 0.2 NM or half a degree less than it has to be; else only when it is so by that much more. */
static int twice(const fplan *p, size_t k, size_t end, sbx_pt at, double hdg, int maybe)
{
    sbx_pt to = p->v[k].fix.pos, was = to;
    double d = sbx_dist_nm(at, to), m = maybe ? 0.2 : -0.2, u, off = 1e9, near;
    size_t i = k;
    while (i > 0 && !p->v[i - 1u].gap && !can_join(p, i - 1u))
        i--;
    if (i > 0 && !p->v[i - 1u].gap)
        off = beside(p->v[i - 1u].fix.pos, to, at, &u);
    if (off < 3.0 - m || d < 3.0 - m) /* on the route: it goes as the route goes */
        return 0;
    near = fmin(6.0, fmin(0.5 * d, 0.7 * off)) + m;
    for (i = k + 1u; i <= end; i++) {
        if (!can_join(p, i))
            continue;
        if (beside(at, to, p->v[i].fix.pos, &u) < 3.0 + m && u > 1.0 - m && u < d - 3.0 + m)
            return 1;
        if (!p->v[i - 1u].gap && beside(was, p->v[i].fix.pos, at, &u) < near && sbx_dist_nm(was, p->v[i].fix.pos) > 0.1 &&
            fabs(sbx_angle(hdg, sbx_bearing(was, p->v[i].fix.pos))) < 110.0 + 2.5 * m)
            return 1;
        was = p->v[i].fix.pos;
    }
    return 0;
}

static double to_turn(const fplan *p, size_t k, sbx_pt at, double hdg)
{
    return sbx_dist_nm(at, p->v[k].fix.pos) > 0.3 ? fabs(sbx_angle(hdg, sbx_bearing(at, p->v[k].fix.pos))) : 0.0;
}

/* From a place on that course it goes on with leg `leg` of its plan, whose leg `from` was the next one. It never goes back to a fix that
 * it has passed, leaves out no more than the way to the first one that it has not passed and back costs, comes past no place twice when
 * that can be helped so, and turns round only when no later one can be had so. r: feet of its turn. */
static void rule(const char *what, const fplan *p, int from, int leg, sbx_pt at, double hdg, double r)
{
    size_t k = (size_t)leg, i, end = p->faf < p->n ? p->faf : p->missed_at < p->n ? p->missed_at - 1u : p->n - 1u, first = p->n, last = 0;
    double out = 0.0, there = 0.0, left = 0.0;
    int again, better = -1;
    while (k < p->n && !can_join(p, k))
        k++;
    if (k > end || leg < from)
        return;
    again = twice(p, k, end, at, hdg, 0);
    for (i = (size_t)from; i <= end; i++) {
        double turn;
        if (!can_join(p, i) || p->v[i].put == FPUT_HERE)
            continue;
        if (first < p->n)
            out += sbx_dist_nm(p->v[last].fix.pos, p->v[i].fix.pos);
        last = i;
        if (i == k)
            left = out;
        if (first == p->n && p->v[i].ends < 0.0f && sbx_dist_nm(at, p->v[i].fix.pos) > 55.0)
            return; /* the beginning of a route, far away: abeam says little */
        if (fabs(passed(p, i, at)) < 0.01)
            return; /* it is abeam at this moment: either is right */
        if (passed(p, i, at) > 0.0) {
            if (i != k)
                continue;
            if (first < p->n) {
                t_fail(__FILE__, __LINE__, "%s: goes back to %s, which it has passed", what, p->v[k].fix.id);
                return;
            }
        }
        if (first == p->n) {
            first = i;
            there = 2.0 * sbx_dist_nm(at, p->v[i].fix.pos) + 2.0 * PI * r / NM_FT;
        }
        if (i == k || out > there - 2.0)
            continue;
        turn = to_turn(p, i, at, hdg);
        if (better < 0 && !twice(p, i, end, at, hdg, 1) && (again || (to_turn(p, k, at, hdg) > 110.5 && (i < k || turn < 109.5))))
            better = (int)i;
    }
    if (first > k)
        return; /* the approach once more */
    t_checks += 2;
    if (left > there * 1.02 + 1.0)
        t_fail(__FILE__, __LINE__, "%s: leaves out %.0f NM from %s to %s, %.0f NM there and back", what, left, p->v[first].fix.id, p->v[k].fix.id, there);
    if (better >= 0)
        t_fail(__FILE__, __LINE__, "%s: goes on at %s, %.0f NM away and %.0f degrees to turn%s; %s is better", what, p->v[k].fix.id,
               sbx_dist_nm(at, p->v[k].fix.pos), to_turn(p, k, at, hdg), again ? ", past a place twice" : "", p->v[better].fix.id);
}

/* The course that it is on: in circles and in a hold not its heading. */
static double course_of(const ac *c)
{
    const fleg *l = c->plan != NULL && (size_t)c->fms.leg < c->plan->n ? &c->plan->v[c->fms.leg] : NULL;
    if (c->nav == NAV_FMS && l != NULL && fleg_is_hold(l) && c->fms.hold_n > 0)
        return (double)l->crs_true;
    if (c->nav == NAV_FMS && l != NULL && c->man != MAN_NONE && fleg_ends_at_fix(l))
        return sbx_bearing(c->pub.pos, l->fix.pos);
    if (c->nav == NAV_HEADING && (c->man != MAN_NONE || fabs(sbx_angle(c->want, c->pub.hdg)) <= 90.0))
        return c->want;
    return c->pub.hdg;
}

static void rejoin(sbx_sim *s, ac *c, const char *what)
{
    int from = c->fms.leg, on = c->nav == NAV_FMS && c->man == MAN_NONE;
    char would[12];
    double hdg = course_of(c);
    (void)fms_would_join(s, c, would);
    DOES(fms_rejoin(s, c, NULL, &said));
    joined(c, what, from, said.joins, would);
    if (!on || c->fms.leg != from) /* else it was on its way there */
        rule(what, c->plan, from, c->fms.leg, c->pub.pos, hdg, fms_cond(c, air_tas(c)).r);
}

/* The same for n places in front of the plan, which was `p` before that: from the last one, as it arrives there. */
static void direct_then(const char *what, const ac *c, const fplan *p, int from, sbx_pt was, size_t n)
{
    size_t k = (size_t)c->fms.leg + n;
    sbx_pt at;
    if (said.joins[0] == '\0' || n == 0 || k >= c->plan->n || strcmp(c->plan->v[k].fix.id, said.joins) != 0 || !c->plan->v[k - 1u].put ||
        k - n >= p->n || strcmp(p->v[k - n].fix.id, said.joins) != 0)
        return;
    at = c->plan->v[k - 1u].fix.pos;
    if (n > 1)
        was = c->plan->v[k - 2u].fix.pos;
    if (sbx_dist_nm(was, at) > 1.0)
        rule(what, p, from, (int)(k - n), at, sbx_bearing(was, at), fms_cond(c, air_tas(c)).r);
}

/* An arrival that comes back beside itself: sent to a place there, it goes on where it is then, and not once more from the start. */
static void hook(void)
{
    static const struct {
        double brg, nm;      /* from the one before */
    } WAY[] = {{0, 0}, {272, 24}, {229, 16}, {127, 15}, {150, 9}, {170, 9}, {192, 9}, {214, 9}, {314, 12}};
    static const struct {
        double brg, nm;      /* from the sixth */
        double hdg;
        int leg;
    } T[] = {{80, 2, 168, 6}, {350, 4, 168, 5}, {90, 9, 195, 6}, {170, 5, 175, 6}};
    sbx_sim *s = fly_world();
    ac *c = fly_ac(s, "A320", fly_pt(s, "XDB").pos, 12000, 240, 250);
    sbx_pt at = fly_pt(s, "KUGAN").pos;
    fdraft d;
    fplan *p;
    size_t i;
    fdraft_init(&d, NULL);
    for (i = 0; i < sizeof WAY / sizeof WAY[0]; i++) {
        char z[8];
        snprintf(z, sizeof z, "HK%u", (unsigned)i);
        at = sbx_offset(at, WAY[i].brg, WAY[i].nm);
        fly_leg(&d, i == 0 ? SBX_PT_IF : SBX_PT_TF, z, at);
    }
    p = fdraft_plan(s, &d);
    T_ASSERT(p != NULL);
    for (i = 0; p != NULL && i < sizeof T / sizeof T[0]; i++) {
        fjoin j;
        sbx_pt from = sbx_offset(p->v[5].fix.pos, T[i].brg, T[i].nm);
        size_t begin;
        for (begin = 0; begin < 3; begin++) { /* whatever it has flown of it */
            int leg = fms_ahead_of(p, begin, from, T[i].hdg, fms_cond(c, 250).r, 0, &j) == 0 ? j.leg : -1;
            t_checks++;
            if (leg != T[i].leg)
                t_fail(__FILE__, __LINE__, "place %u from leg %u on: leg %d, not %d", (unsigned)i, (unsigned)begin, leg, T[i].leg);
        }
    }
    fplan_drop(p);
    sbx_sim_free(s);
}

/* The next fix takes a sharp turn, and the one after it does not. It turns round when much of the route lies between them, and else not. */
static void turns_round(void)
{
    static const struct {
        double nm;           /* between them */
        int how, leg;
    } T[] = {{40, 0, 1}, {100, 0, 0}, {300, 0, 0}, {40, FAHEAD_FIRST, 0}};
    sbx_sim *s = fly_world();
    ac *c = fly_ac(s, "A320", fly_pt(s, "XDB").pos, 12000, 30, 250);
    sbx_pt first = fly_pt(s, "KUGAN").pos, from = sbx_offset(first, 340, 20);
    size_t i;
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        fdraft d;
        fplan *p;
        fjoin j;
        fdraft_init(&d, NULL);
        fly_leg(&d, SBX_PT_IF, "TR0", first);
        fly_leg(&d, SBX_PT_TF, "TR1", sbx_offset(first, 90, T[i].nm));
        fly_leg(&d, SBX_PT_TF, "TR2", sbx_offset(first, 90, T[i].nm + 50.0));
        p = fdraft_plan(s, &d);
        T_ASSERT(p != NULL);
        if (p == NULL)
            break;
        T_EQ_INT(fms_ahead_of(p, 0, from, 30, fms_cond(c, 250).r, T[i].how, &j), 0);
        t_checks++;
        if (j.leg != T[i].leg)
            t_fail(__FILE__, __LINE__, "%.0f NM between them: leg %d, not %d", T[i].nm, j.leg, T[i].leg);
        fplan_drop(p);
    }
    sbx_sim_free(s);
}

/* From any place in any direction, back onto the plan or to a place outside of it and then on. */
static void from_anywhere(void)
{
    static const char *const ROUTE[] = {"SOKRA UX14 LUMIX LUMI2R/28L XXDB", "KUGAN CAV XDB BRV VELBO ROSDI OSTIM XXDB", "PELIX BANOR BANO2R/28R XXDB",
                                        "LUMIX CAV BANOR PELIX KUGAN CAV LUMIX TEVKA BRV", "VELBO X7 BRV XDB CAV KUGAN"};
    static const char *const APP[] = {"I28L", NULL, "I28R", NULL, NULL};
    uint32_t seed;
    unsigned joins = 0;
    for (seed = 1; seed <= 1500; seed++) {
        uint32_t d = seed * 7919u;
        size_t r = dice(&d, 5);
        sbx_sim *s = fly_world();
        ac *c = in_the_air(s, "A320", "XDB", dice(&d, 360), 5 + dice(&d, 80), 9000 + 1000 * dice(&d, 10), dice(&d, 360));
        char what[120], one[16], two[16];
        const char *to[2];
        size_t n = 1u + dice(&d, 2);
        fplan *before;
        sbx_pt was;
        int from;
        to[0] = one;
        to[1] = two;
        snprintf(one, sizeof one, "XDB%03u%03u", 1u + dice(&d, 360), 1u + dice(&d, 60));
        snprintf(two, sizeof two, "BRV%03u%03u", 1u + dice(&d, 360), 1u + dice(&d, 60));
        DOES(fms_route(s, c, ROUTE[r], NULL, NULL, &said));
        if (APP[r] != NULL)
            DOES(fms_approach(s, c, APP[r], NULL, 1, &said));
        c->fms.leg = (int)dice(&d, (uint32_t)(c->plan->faf < c->plan->n ? c->plan->faf : c->plan->n)); /* so much of it is flown */
        fms_no_way(&c->fms);
        ac_place(s, c, c->pub.pos, c->pub.alt_ft, dice(&d, 360), 250);
        fly_heading(c, c->pub.hdg, 0);
        c->told_hdg = 1;
        memset(&said, 0, sizeof said);
        was = c->pub.pos;
        from = c->fms.leg;
        if (dice(&d, 2) == 0) {
            double hdg = course_of(c);
            snprintf(what, sizeof what, "seed %u, %s, rejoin", (unsigned)seed, ROUTE[r]);
            if (fms_rejoin(s, c, NULL, &said) == 0 && c->fms.leg >= from) {
                rule(what, c->plan, from, c->fms.leg, was, hdg, fms_cond(c, air_tas(c)).r);
                joins++;
            }
        } else {
            snprintf(what, sizeof what, "seed %u, %s, direct %s %s", (unsigned)seed, ROUTE[r], one, n > 1 ? two : "");
            before = fplan_keep(c->plan);
            DOES(fms_direct_to(s, c, to, n, FDCT_ON, &said));
            if (said.joins[0] != '\0') {
                direct_then(what, c, before, from, was, n);
                joins++;
            }
            fplan_drop(before);
        }
        sbx_sim_free(s);
    }
    T_ASSERT(joins > 1000);
}

/* A route that goes round: all of it is flown, the long way is not cut short. */
static void bent_routes(void)
{
    static const char ROUND[] = "KUGAN CAV XDB BRV VELBO";
    sbx_sim *s = fly_world();
    ac *c = in_the_air(s, "B738", "KUGAN", 0, 0.5, 9000, 185);
    uint32_t id = c->pub.id;
    char flew[300];
    const char *two[] = {"LUMIX", "BANOR"};
    /* it is over the first point: the second one is next, not the airport at the end, which is near */
    DOES(fms_route(s, c, ROUND, "XXDB", "XXDK", &said));
    DOES(fms_put(s, c, NULL, -1, &said));
    ac_place(s, c, sbx_offset(fly_pt(s, "KUGAN").pos, 0, 0.5), 9000, 185, 240);
    fly_heading(c, 185, 0);
    T_EQ_INT(fms_file(s, c, ROUND, "XXDB", "XXDK", &said), 1);
    T_ASSERT(strcmp(said.joins, "KUGAN") == 0 || strcmp(said.joins, "CAV") == 0);
    T_EQ_INT(follow(s, id, 2 * 3600.0, flew, sizeof flew), E_GONE);
    T_ASSERT(strstr(flew, "CAV XDB BRV VELBO XXDK") != NULL);
    sbx_sim_free(s);
    /* before the first one, and abeam the second */
    s = fly_world();
    c = in_the_air(s, "A320", "KUGAN", 350, 15, 9000, 170);
    DOES(fms_route(s, c, ROUND, "XXDB", "XXDK", &said));
    OK(c->pub.id, "fh 170");
    rejoin(s, c, "before the first point");
    T_EQ_STR(said.joins, "KUGAN");
    ac_place(s, c, sbx_offset(fly_pt(s, "CAV").pos, 90, 9), 9000, 185, 300);
    OK(c->pub.id, "fh 188");
    play_run(s, 60);
    rejoin(s, c, "abeam CAV");
    T_EQ_STR(said.joins, "XDB");
    /* two points outside of it, then the rest: the next one ahead, and not the end */
    DOES(fms_direct_to(s, c, two, 2, FDCT_ON, &said));
    T_ASSERT(strcmp(said.joins, "XXDK") != 0);
    T_ASSERT(strcmp(said.joins, "XDB") == 0 || strcmp(said.joins, "BRV") == 0);
    sbx_sim_free(s);
}

/* An arrival with a long way round the airport: led off it at its beginning, it does not cut across. */
static void downwind(void)
{
    static const char *const DO[] = {"fh 130", "tl 60", "orbit l", "orbit r"};
    size_t i;
    for (i = 0; i < sizeof DO / sizeof DO[0]; i++) {
        sbx_sim *s = fly_world();
        ac *c = in_the_air(s, "A320", "LUMIX", 110, 5, 14000, 107);
        uint32_t id = c->pub.id;
        double t;
        DOES(fms_route(s, c, "LUMIX LUMI2R/28L XXDB", NULL, NULL, &said));
        DOES(fms_put(s, c, "DB501", -1, &said));
        ac_place(s, c, sbx_offset(fly_pt(s, "DB501").pos, 285, 18), 12000, 105, 260);
        DOES(fms_approach(s, c, "I28L", NULL, 1, &said));
        DOES(fms_as_filed(s, c, &said));
        OK(id, DO[i]);
        play_run(s, 50);
        rejoin(s, c, DO[i]);
        T_ASSERT(strcmp(said.joins, "DB501") == 0 || strcmp(said.joins, "DB502") == 0);
        for (t = 0.0; t < 1500.0 && strcmp(c->plan->v[c->fms.leg].fix.id, "GERPA") != 0; t += DT)
            play_step(s);
        T_ASSERT(t < 1500.0); /* round the north, by DB503 */
        T_EQ_INT(fly_on(s, id, 2400, 0), E_LANDED);
        sbx_sim_free(s);
    }
}

/* Cleared for an approach or expecting one, led away, and back by one of the ways there are: never low far from the runway. */
static void never_low(void)
{
    static const char *const VIA[] = {"KUGAN"};
    int k;
    for (k = 0; k < 8; k++) {
        sbx_sim *s = fly_world();
        ac *c = in_the_air(s, "B744", "LUMIX", 290, 25, 16000, 110);
        uint32_t id = c->pub.id;
        double low = 1e9;
        int end = E_TIME;
        DOES(fms_route(s, c, "LUMIX LUMI2R/28L XXDB", NULL, NULL, &said));
        DOES(fms_approach(s, c, "I28L", NULL, k < 4, &said));
        DOES(fms_as_filed(s, c, &said));
        play_run(s, 300);
        OK(id, "tl 30");
        play_run(s, 60);
        switch (k % 4) {
        case 0: DOES(fms_direct_to(s, c, VIA, 1, FDCT_ON, &said)); break;
        case 1: DOES(fms_rejoin(s, c, "DB502", &said)); break;
        case 2: DOES(fms_rejoin(s, c, NULL, &said)); break;
        default: DOES(fms_direct(s, c, "DB502", -1, &said)); break;
        }
        while (end == E_TIME && s->st.ms < 5400000u) {
            c = sim_get(s, id);
            if (sbx_dist_nm(c->pub.pos, s->f->g.pl.o) > 13.0)
                low = fmin(low, c->pub.alt_ft);
            if (c->fms.cleared == 0 && (size_t)c->fms.leg + 1u >= c->plan->app_at && c->nav == NAV_FMS) /* it expected it until now */
                DOES(fms_clear_approach(s, c, &said));
            end = fly_on(s, id, DT, 0);
        }
        T_EQ_INT(end, E_LANDED);
        t_checks++;
        if (low < 3900.0) /* GERPA: 4,000 */
            t_fail(__FILE__, __LINE__, "way %d: at %.0f ft far from the runway", k, low);
        sbx_sim_free(s);
    }
}

/* Cleared for an approach and on its way down, then told to intercept a course: it does not climb back to where it began. */
static void no_climb(void)
{
    sbx_sim *s = fly_world();
    ac *c = in_the_air(s, "A320", "LUMIX", 290, 25, 16000, 110);
    uint32_t id = c->pub.id;
    double top;
    DOES(fms_route(s, c, "LUMIX LUMI2R/28L XXDB", NULL, NULL, &said));
    DOES(fms_approach(s, c, "I28L", NULL, 1, &said));
    while (sim_get(s, id)->pub.alt_ft > 9000.0 && s->st.ms < 3600000u)
        play_step(s);
    c = sim_get(s, id);
    T_ASSERT(c->fms.cleared == 1 && c->pub.alt_ft <= 9000.0);
    top = c->pub.alt_ft;
    OK(id, "tl 40");
    DOES(fms_join(s, sim_get(s, id), "GERPA", 120, 0, &said));
    while (sim_get(s, id)->fms.join && s->st.ms < 3600000u) {
        T_ASSERT(sim_get(s, id)->pub.alt_ft < top + 150.0);
        play_step(s);
    }
    T_ASSERT(sim_get(s, id)->nav == NAV_FMS && sim_get(s, id)->fms.vnav == VNAV_GLIDE);
    T_EQ_INT(fly_on(s, id, 3600, 0), E_LANDED);
    sbx_sim_free(s);
}

/* Vectors to a final: it turns onto it only on the approach's side, before the final approach fix, and not from behind. Else it
 * flies on as it was told, says so once, and that is what is drawn. */
static void vectors_from(void)
{
    static const struct {
        double brg, nm, hdg; /* from the threshold of 28L and the heading, magnetic */
        int joins;
    } T[] = {{278, 40, 200, 0}, {278, 40, 98, 0}, {110, 13, 308, 1}, {86, 13, 248, 1}, {90, 9, 188, 1}, {90, 5, 188, 0}, {92, 14, 188, 1}, {150, 8, 308, 0},
             {90, 14, 170, 0}, {98, 3, 278, 0}, {98, 12, 278, 1}};
    size_t i, k;
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        sbx_sim *s = fly_world();
        const char *text = TE(sweatbox_fmsreport_no_final);
        static sbx_fms o;
        rwview rv;
        sbx_pt th, at;
        ac *c;
        uint32_t id;
        gpose p;
        double t = 0.0, var, off = 0.0;
        T_EQ_INT(rw_find(&s->f->g, "28L", &rv), 0);
        th = sbx_from_xy(&s->f->g.pl, rw_at(&rv, rv.thr, 0.0));
        var = fms_var(s);
        at = sbx_offset(th, sbx_norm360(T[i].brg + var), T[i].nm);
        c = in_the_air(s, "A320", "XDB", 290, 25, 3000, 110);
        id = c->pub.id;
        ac_place(s, c, at, 3000, sbx_norm360(T[i].hdg + var), 200);
        c->want = sbx_norm360(T[i].hdg + var);
        c->hold_alt = 3000;
        DOES(fms_approach(s, c, "I28L", "vectors", 1, &said));
        T_EQ_INT(fms_will_join(c, &p), T[i].joins);
        T_EQ_INT(sbx_sim_fms(s, id, &o), 1);
        for (; t < 900.0 && sim_get(s, id)->nav == NAV_HEADING; t += DT) {
            play_step(s);
            if (t < 200.0 && !T[i].joins && o.npt > 1u)
                for (k = 0, off = 1e9; k < 40u; k++) /* it is on the line that was drawn */
                    off = fmin(off, sbx_dist_nm(sim_get(s, id)->pub.pos,
                                                sbx_offset(o.pt[0], sbx_bearing(o.pt[0], o.pt[1]), (double)k * 0.5)));
        }
        c = sim_get(s, id);
        t_checks++;
        if ((c->nav == NAV_FMS) != T[i].joins)
            t_fail(__FILE__, __LINE__, "from %.0f, %.0f NM, with heading %.0f: joins %d", T[i].brg, T[i].nm, T[i].hdg, c->nav == NAV_FMS);
        T_EQ_INT((long long)times_heard(text), !T[i].joins);
        if (T[i].joins)
            T_EQ_INT(fly_on(s, id, 1200, 0), E_LANDED);
        else {
            T_ASSERT(off < 0.3);
            T_ASSERT(fabs(sbx_angle(c->pub.hdg, T[i].hdg + var)) < 1.0);
            T_ASSERT(fabs(c->pub.alt_ft - 3000.0) < 20.0);
        }
        sbx_sim_free(s);
    }
}

/* It is on the first fix of its arrival, or has just passed it: on along the arrival, without a circle back; and so it is drawn. */
static void begins_here(void)
{
    static const double PAST[] = {0.0, 0.6, 2.0, -1.5};
    static const char *const HOW[] = {"star LUMIX", "route"};
    size_t i, j, k;
    for (j = 0; j < 2; j++)
        for (i = 0; i < sizeof PAST / sizeof PAST[0]; i++) {
            sbx_sim *s = fly_world();
            sbx_pt a = fly_pt(s, "LUMIX").pos, b = fly_pt(s, "DB501").pos;
            double crs = sbx_bearing(a, b), turned = 0.0, was, t, line = 0.0;
            ac *c = in_the_air(s, "A320", "LUMIX", 290, 1, 15000, 110);
            uint32_t id = c->pub.id;
            static sbx_fms o;
            ac_place(s, c, sbx_offset(a, crs, PAST[i]), 15000, crs, 300);
            c->want = crs;
            if (j == 0)
                DOES(fms_star(s, c, "LUMI2R", "LUMIX", "28L", &said));
            else
                DOES(fms_route(s, c, "LUMIX LUMI2R/28L XXDB", NULL, NULL, &said));
            T_EQ_INT(c->nav, NAV_FMS);
            T_EQ_INT(sbx_sim_fms(s, id, &o), 1);
            for (k = 0; k + 1u < o.npt && sbx_dist_nm(o.pt[k + 1u], b) > 3.0; k++)
                line += sbx_dist_nm(o.pt[k], o.pt[k + 1u]);
            t_checks++;
            if (line > sbx_dist_nm(c->pub.pos, b) + 1.0)
                t_fail(__FILE__, __LINE__, "%s, %.1f NM past it: the line drawn takes %.1f NM", HOW[j], PAST[i], line);
            for (t = 0.0, was = c->pub.hdg; t < 240.0 && sbx_dist_nm(sim_get(s, id)->pub.pos, b) > 4.0; t += DT) {
                play_step(s);
                turned += fabs(sbx_angle(was, sim_get(s, id)->pub.hdg));
                was = sim_get(s, id)->pub.hdg;
            }
            t_checks++;
            if (turned > 30.0)
                t_fail(__FILE__, __LINE__, "%s, %.1f NM past it: turns %.0f degrees", HOW[j], PAST[i], turned);
            sbx_sim_free(s);
        }
}

/* What the window draws from says it: legs without an end, the turns of a hold, a missed approach. */
static void as_read(void)
{
    sbx_sim *s = fly_world();
    ac *c = in_the_air(s, "A320", "GERPA", 98, 4, 3000, 275);
    uint32_t id = c->pub.id;
    static sbx_fms o;
    size_t i, open = 0, holds = 0;
    DOES(fms_approach(s, c, "I28L", NULL, 1, &said));
    play_step(s);
    T_EQ_INT(sbx_sim_get(s, id)->missed, 0);
    while (sim_get(s, id)->pub.alt_ft > 1500.0 && s->st.ms < 1800000u)
        play_step(s);
    OK(id, "ga");
    play_run(s, 30);
    T_EQ_INT(sbx_sim_get(s, id)->missed, 1);
    T_EQ_INT(sbx_sim_fms(s, id, &o), 1);
    for (i = 0; i < o.nleg; i++)
        if (o.leg[i].flags & SBX_FL_HOLD) {
            holds++;
            T_ASSERT(o.leg[i].turn == 'L' || o.leg[i].turn == 'R');
        }
    T_ASSERT(holds == 1u);
    sbx_sim_free(s);
    s = fly_world();
    c = lined_up(s, "A320", "28L");
    DOES(fms_route(s, c, "VELB1V.ROSDI VELBO", "XXDB", "YYLO", &said));
    T_EQ_INT(sbx_sim_fms(s, c->pub.id, &o), 1);
    for (i = 0; i < o.nleg; i++)
        open += (o.leg[i].flags & SBX_FL_OPEN) != 0;
    T_EQ_INT((long long)open, 1);
    sbx_sim_free(s);
}

/* Every way to be off the route, and back. */
static void deviations(void)
{
    static const char *const ON_LINE[] = {"fh 200", "fh 20", "tr 40", "tl 90", "orbit l", "orbit r", "ml3", "mr3"};
    size_t i;
    sbx_sim *s;
    ac *c;
    uint32_t id;
    fms_holding h;
    for (i = 0; i < sizeof ON_LINE / sizeof ON_LINE[0]; i++) {
        s = fly_world();
        c = in_the_air(s, "A320", "SOKRA", 100, 10, 20000, 110);
        id = c->pub.id;
        DOES(fms_route(s, c, "SOKRA UX14 LUMIX CAV BANOR PELIX", NULL, "YYLO", &said));
        DOES(fms_put(s, c, "LUMIX", -1, &said));
        play_run(s, 30);
        if (play_cmd(s, id, ON_LINE[i]) == 0) { /* not every one is for an aircraft on a route */
            play_run(s, 130);
            rejoin(s, c, ON_LINE[i]);
            T_ASSERT(strcmp(said.joins, "LUMIX") == 0 || strcmp(said.joins, "CAV") == 0);
            T_EQ_INT(c->man, MAN_NONE);
            T_EQ_INT(c->told_hdg, 0);
        }
        sbx_sim_free(s);
    }
    s = fly_world();
    c = in_the_air(s, "A320", "SOKRA", 100, 10, 20000, 110);
    id = c->pub.id;
    DOES(fms_route(s, c, "SOKRA UX14 LUMIX CAV BANOR PELIX", NULL, "YYLO", &said));
    DOES(fms_put(s, c, "LUMIX", -1, &said));
    /* beside it */
    DOES(fms_offset(s, c, 6, &said));
    play_run(s, 200);
    rejoin(s, c, "offset");
    T_ASSERT(fabs(c->fms.offset_ft) < 1.0);
    /* a hold here, one at a fix, an arc, a radial */
    memset(&h, 0, sizeof h);
    h.inbound = -1;
    h.turn = 1;
    DOES(fms_hold(s, c, NULL, &h, &said));
    play_run(s, 400);
    T_ASSERT(c->fms.hold_n >= 1);
    rejoin(s, c, "hold here");
    T_ASSERT(strcmp(said.joins, "LUMIX") == 0 || strcmp(said.joins, "CAV") == 0);
    DOES(fms_hold(s, c, "CAV", &h, &said));
    T_EQ_INT(fly_on(s, id, 2400, 1), E_HOLDS);
    rejoin(s, c, "hold at a fix");
    T_EQ_STR(said.joins, "BANOR");
    DOES(fms_arc(s, c, "XDB", 30, 1, -1, &said));
    play_run(s, 200);
    rejoin(s, c, "arc");
    DOES(fms_join(s, c, "BRV", 40, 1, &said));
    play_run(s, 100);
    rejoin(s, c, "radial");
    /* while it is away on a heading, what it passes abeam is behind it */
    OK(id, "fh 60");
    for (i = 0; i < 6; i++) {
        int was = c->fms.leg;
        play_run(s, 60);
        c = sim_get(s, id);
        T_ASSERT(c->fms.leg >= was);
    }
    sbx_sim_free(s);
}

/* Out of an approach: around, out of the missed approach, from the circuit, from beside the runway. */
static void from_approaches(void)
{
    static const char *const HOW[] = {"ga", "fh 200", "orbit l", "eld 28L"};
    size_t i;
    for (i = 0; i < sizeof HOW / sizeof HOW[0]; i++) {
        sbx_sim *s = fly_world();
        ac *c = in_the_air(s, "A320", "GERPA", 20, 12, 5000, 200);
        uint32_t id = c->pub.id;
        int k;
        DOES(fms_route(s, c, "GERPA XXDB", NULL, NULL, &said));
        DOES(fms_approach(s, c, "I28L", "GERPA", 1, &said));
        for (k = 0; k < 6000 && c->pub.st != SBX_ST_FINAL; k++)
            play_step(s);
        OK(id, HOW[i]);
        play_run(s, 90);
        c = sim_get(s, id);
        T_ASSERT(c != NULL && c->plan != NULL && !c->pub.on_ground);
        {
            char would[12];
            (void)fms_would_join(s, c, would);
            DOES(fms_rejoin(s, c, NULL, &said));
            T_EQ_STR(said.joins, would);
            T_EQ_INT(c->nav, NAV_FMS);
        }
        k = fly_on(s, id, 3600, 0); /* it lands, or holds where the missed approach ends */
        if (k != E_LANDED) {
            T_ASSERT(c->fms.hold_n >= 1);
            DOES(fms_approach(s, c, "I28L", NULL, 1, &said));
            T_EQ_INT(fly_on(s, id, 3600, 0), E_LANDED);
        }
        sbx_sim_free(s);
    }
}

/* ---- direct to, and then ------------------------------------------------------------------- */

static void direct_to(void)
{
    sbx_sim *s = fly_world();
    ac *c = in_the_air(s, "A320", "SOKRA", 100, 10, 20000, 110);
    uint32_t id = c->pub.id;
    const char *one[] = {"XDB"}, *bad[] = {"XDB", "QQQQQ"}, *two[] = {"XDB", "OSTIM"};
    char flew[300];
    const fplan *was;
    DOES(fms_route(s, c, "SOKRA UX14 LUMIX CAV BANOR PELIX", NULL, "YYLO", &said));
    DOES(fms_put(s, c, "LUMIX", -1, &said));
    /* in the plan: from there on */
    DOES(fms_direct(s, c, "CAV", -1, &said));
    T_EQ_STR(said.joins, "CAV");
    /* all or nothing */
    was = c->plan;
    memset(&said, 0, sizeof said);
    T_EQ_INT(fms_direct_to(s, c, bad, 2, FDCT_ON, &said), -1);
    T_ASSERT(play_like(said.err, play_text(TE(sweatbox_fms_no_fix), "QQQQQ")));
    T_ASSERT(c->plan == was);
    /* outside of it: then the rest of the plan, from the next leg ahead */
    DOES(fms_direct_to(s, c, one, 1, FDCT_ON, &said));
    T_EQ_STR(said.joins, "BANOR");
    T_EQ_STR(c->plan->v[c->fms.leg].fix.id, "XDB");
    T_EQ_INT(c->plan->v[c->fms.leg].gap, 0);
    T_EQ_INT(follow(s, id, 1500.0, flew, sizeof flew), E_TIME);
    T_ASSERT(strstr(flew, "XDB BANOR PELIX") == flew);
    sbx_sim_free(s);
    /* told where it joins; and nothing behind it */
    s = fly_world();
    c = in_the_air(s, "A320", "SOKRA", 100, 10, 20000, 110);
    id = c->pub.id;
    DOES(fms_route(s, c, "SOKRA UX14 LUMIX CAV BANOR PELIX", NULL, "YYLO", &said));
    DOES(fms_direct_to(s, c, two, 2, FDCT_ONLY, &said));
    T_EQ_STR(said.joins, "");
    DOES(fms_then(s, c, NULL, "PELIX", &said));
    T_EQ_INT(follow(s, id, 1800.0, flew, sizeof flew), E_TIME);
    T_ASSERT(strstr(flew, "XDB OSTIM PELIX") == flew);
    DOES(fms_direct_to(s, c, one, 1, FDCT_ONLY, &said));
    T_EQ_INT(fly_on(s, id, 3600, 1), E_HEADING);
    T_ASSERT(play_was_heard(TE(sweatbox_fmsreport_only)));
    sbx_sim_free(s);
}

/* ---- as filed; and a new route in flight ------------------------------------------------------ */

static void as_filed(void)
{
    sbx_sim *s = fly_world();
    ac *c = lined_up(s, "A320", "28L");
    uint32_t id = c->pub.id;
    double top = 0.0;
    int k;
    DOES(fms_route(s, c, "LUMI1A.LUMIX UX14 CAV BANOR", "XXDB", "YYLO", &said));
    c->pub.cruise_ft = 24000;
    /* without it the altitude is the one that was assigned, and "on course" does not change that */
    OK(id, "cto");
    play_run(s, 200);
    OK(id, "cm 6000");
    OK(id, "fh 300");
    play_run(s, 200);
    DOES(fms_rejoin(s, c, NULL, &said));
    play_run(s, 200);
    T_ASSERT(fabs(c->pub.alt_ft - 6000.0) < 30.0);
    /* all of it: up to the level that was filed */
    DOES(fms_as_filed(s, c, &said));
    for (k = 0; k < 1200 * 5; k++) {
        play_step(s);
        top = fmax(top, sim_get(s, id)->pub.alt_ft);
    }
    T_ASSERT(fabs(top - 24000.0) < 60.0);
    sbx_sim_free(s);
    /* down by itself for the arrival, in time for what is published */
    s = fly_world();
    c = in_the_air(s, "A320", "SOKRA", 290, 70, 33000, 112);
    c->pub.cruise_ft = 33000;
    id = c->pub.id;
    DOES(fms_route(s, c, "SOKRA LUMIX LUMI2R/28L XXDB", NULL, NULL, &said));
    DOES(fms_as_filed(s, c, &said));
    for (k = 0; k < 3600 * 5 && strcmp(c->plan->v[c->fms.leg].fix.id, "DB502") != 0; k++)
        play_step(s);
    T_ASSERT(c->pub.alt_ft > 9900.0 && c->pub.alt_ft < 13100.0); /* DB501: 10,000 to 13,000 */
    sbx_sim_free(s);
}

static void new_route(void)
{
    sbx_sim *s = fly_world();
    ac *c = in_the_air(s, "A320", "LUMIX", 100, 12, 20000, 90);
    char flew[300];
    const fplan *was;
    int from;
    DOES(fms_route(s, c, "SOKRA UX14 LUMIX CAV BANOR PELIX", NULL, "YYLO", &said));
    DOES(fms_put(s, c, "CAV", -1, &said));
    ac_place(s, c, sbx_offset(fly_pt(s, "LUMIX").pos, sbx_bearing(fly_pt(s, "LUMIX").pos, fly_pt(s, "CAV").pos), 5), 20000, 85, air_shown_at(c, 400, 20000));
    play_run(s, 5);
    /* on its plan: it takes over, ahead of where it is */
    T_EQ_INT(fms_file(s, c, "SOKRA LUMIX XDB OSTIM", NULL, "YYLO", &said), 1);
    joined(c, "new route", 0, said.joins, NULL);
    T_EQ_STR(said.joins, "XDB");
    /* on a heading: it stays on that, and "on course" is along the new one */
    OK(c->pub.id, "fh 90");
    T_EQ_INT(fms_file(s, c, "SOKRA LUMIX CAV PELIX", NULL, "YYLO", &said), 0);
    T_ASSERT(c->nav == NAV_HEADING && c->told_hdg);
    play_run(s, 60);
    from = c->fms.leg;
    rejoin(s, c, "onto the new route");
    T_ASSERT(c->fms.leg >= from);
    T_EQ_STR(said.joins, "CAV");
    /* a route in which nothing is known is refused, and nothing changes */
    was = c->plan;
    memset(&said, 0, sizeof said);
    T_EQ_INT(fms_file(s, c, "QQQQQ WWWWW", NULL, "YYLO", &said), -1);
    T_ASSERT(said.err[0] != '\0' && c->plan == was && c->nav == NAV_FMS);
    T_EQ_INT(follow(s, c->pub.id, 600.0, flew, sizeof flew), E_TIME);
    T_ASSERT(strstr(flew, "CAV PELIX") == flew);
    sbx_sim_free(s);
}

/* ---- anything, at any time ------------------------------------------------------------------- */

/* One deviation of a random kind. 0: done; -1: it was refused, which is all right. */
static int lead_away(sbx_sim *s, ac *c, uint32_t *seed, char *what, size_t cap)
{
    static const char *const FIX[] = {"XDB", "BRV", "CAV", "KUGAN", "OSTIM", "VELBO", "LUMIX", "PELIX", "TEVKA"};
    const char *fix = FIX[dice(seed, 9)], *fix2 = FIX[dice(seed, 9)], *both[2];
    fms_holding h;
    char line[40];
    size_t n;
    int then, from;
    fplan *before;
    sbx_pt was;
    memset(&h, 0, sizeof h);
    h.inbound = -1;
    h.turn = dice(seed, 2) ? 1 : -1;
    memset(&said, 0, sizeof said);
    switch (dice(seed, 10)) {
    case 0: case 1:
        snprintf(line, sizeof line, "fh %u", 1u + dice(seed, 360));
        break;
    case 2: snprintf(line, sizeof line, "orbit %c", h.turn > 0 ? 'r' : 'l'); break;
    case 3: snprintf(what, cap, "offset"); return fms_offset(s, c, (double)h.turn * (2.0 + dice(seed, 8)), &said);
    case 4: snprintf(what, cap, "hold here"); return fms_hold(s, c, NULL, &h, &said);
    case 5: snprintf(what, cap, "hold at %s", fix); return fms_hold(s, c, fix, &h, &said);
    case 6:
        both[0] = fix;
        both[1] = fix2;
        snprintf(what, cap, "direct %s %s", fix, fix2);
        n = 1u + dice(seed, 2);
        was = c->pub.pos;
        from = c->fms.leg;
        then = dice(seed, 2) ? FDCT_ON : FDCT_ONLY;
        before = fplan_keep(c->plan);
        if (fms_direct_to(s, c, both, n, then, &said) != 0)
            then = -1;
        if (then == FDCT_ON)
            direct_then(what, c, before, from, was, n);
        fplan_drop(before);
        return then < 0 ? -1 : 0;
    case 7: snprintf(what, cap, "arc"); return fms_arc(s, c, "XDB", 15.0 + dice(seed, 20), (int)dice(seed, 2) * 2 - 1, -1, &said);
    case 8: snprintf(what, cap, "join %s", fix); return fms_join(s, c, fix, dice(seed, 360), (int)dice(seed, 2), &said);
    default: snprintf(what, cap, "depart %s", fix); return fms_depart(s, c, fix, dice(seed, 360), &said);
    }
    snprintf(what, cap, "%s", line);
    return play_cmd(s, c->pub.id, line);
}

/* Saved and opened again, it goes on exactly as the one that was not. */
static void twin(sbx_sim *s, int far, const char *what)
{
    sbx_sim *t = far ? far_world() : fly_world();
    char err[200] = "", heard[sizeof play_heard];
    buf x, y;
    int i;
    memcpy(heard, play_heard, sizeof heard);
    buf_init(&x, 1u << 22);
    buf_init(&y, 1u << 22);
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    T_EQ_INT(sbx_sim_load(t, buf_slice(&x), err, sizeof err), 0);
    T_EQ_STR(err, "");
    sbx_sim_set_paused(t, 0);
    for (i = 0; i < 100; i++) {
        sbx_sim_step(t);
        play_step(s);
    }
    x.len = 0;
    T_EQ_INT(sbx_sim_save(s, &x), 0);
    T_EQ_INT(sbx_sim_save(t, &y), 0);
    t_checks++;
    if (!slice_eq(buf_slice(&x), buf_slice(&y)))
        t_fail(__FILE__, __LINE__, "%s: goes another way after it was saved and opened", what);
    buf_free(&x);
    buf_free(&y);
    sbx_sim_free(t);
}

/* A whole flight, up to three deviations, each with "on course" after it, and the end that belongs to it. */
static void anything(void)
{
    static const char *const OUT[] = {"ROSDI ROSD1N XXDB", "OSTIM X21 XDB CAV LUMIX LUMI2R XXDB", "BANOR XXDB", "VELBO X7 BRV XDB CAV BANOR XXDB"};
    static const char *const TYPE[] = {"A320", "B744", "DH8D", "B738"};
    uint32_t seed;
    unsigned joins = 0, back = 0;
    for (seed = 1; seed <= 60; seed++) {
        uint32_t d = seed * 7919u, id;
        sbx_sim *s = far_world();
        ac *c = lined_up(s, TYPE[dice(&d, 4)], dice(&d, 2) ? "28L" : "10R");
        const char *route = OUT[dice(&d, 4)];
        char what[80] = "", all[160];
        int k, end = E_TIME;
        id = c->pub.id;
        DOES(fms_route(s, c, route, "XXFA", NULL, &said));
        DOES(fms_as_filed(s, c, &said));
        OK(id, "cto");
        end = fly_on(s, id, 400.0 + dice(&d, 2000), 0);
        for (k = 0; k < 3 && end == E_TIME; k++) {
            int from, r, on;
            double hdg;
            char would[12] = "";
            c = sim_get(s, id);
            if (c->nav != NAV_FMS || (c->plan->faf < c->plan->n && (size_t)c->fms.leg + 1u >= c->plan->faf))
                break; /* on its final */
            r = lead_away(s, c, &d, what, sizeof what);
            snprintf(all, sizeof all, "seed %u, %s, %s", (unsigned)seed, route, what);
            if (r == 0) {
                end = fly_on(s, id, 60.0 + dice(&d, 500), 0);
                if (end != E_TIME)
                    break;
                c = sim_get(s, id);
                if (seed % 3u == 0)
                    twin(s, 1, all);
                if (seed % 5u == 0) { /* back in time, and forward again */
                    uint32_t ms = s->st.ms;
                    ac was = *sim_get(s, id);
                    T_ASSERT(sbx_sim_rewind(s, 40) > 0);
                    sbx_sim_set_paused(s, 0);
                    sbx_check_init(&play_check);
                    while (s->st.ms < ms)
                        play_step(s);
                    c = sim_get(s, id);
                    T_ASSERT(memcmp(&was.pub.pos, &c->pub.pos, sizeof was.pub.pos) == 0 && was.pub.alt_ft == c->pub.alt_ft &&
                             was.pub.hdg == c->pub.hdg && was.fms.leg == c->fms.leg && was.fms.s == c->fms.s && was.nav == c->nav);
                    back++;
                }
                c = sim_get(s, id);
                from = c->fms.leg;
                on = c->nav == NAV_FMS && c->man == MAN_NONE;
                hdg = course_of(c);
                (void)fms_would_join(s, c, would);
                DOES(fms_rejoin(s, c, NULL, &said));
                if (!on || c->fms.leg != from)
                    rule(all, c->plan, from, c->fms.leg, c->pub.pos, hdg, fms_cond(c, air_tas(c)).r);
                if (c->fms.put == 0)
                    joined(c, all, from <= c->fms.leg ? from : c->fms.leg, said.joins, would);
                DOES(fms_as_filed(s, c, &said));
                joins++;
            }
            end = fly_on(s, id, 200.0 + dice(&d, 1500), 0);
        }
        if (end == E_TIME)
            end = fly_on(s, id, 5 * 3600.0, 0);
        t_checks++;
        if (end != E_GONE || times_heard(play_text(TE(sweatbox_notice_landed_elsewhere), "XXDB")) != 1)
            t_fail(__FILE__, __LINE__, "seed %u, %s, last %s: does not land (%d): %s", (unsigned)seed, route, what, end, play_heard);
        sbx_sim_free(s);
    }
    T_ASSERT(joins > 60 && back > 5);
}

void suite_sbx_fmsjoin(void)
{
    whole_flights();
    nobody_there();
    lower_there();
    whole_departures();
    take_off_heading();
    no_vectors();
    not_cleared();
    the_rule();
    hook();
    turns_round();
    from_anywhere();
    cannot_cross();
    bent_routes();
    downwind();
    deviations();
    never_low();
    no_climb();
    vectors_from();
    begins_here();
    as_read();
    from_approaches();
    direct_to();
    as_filed();
    new_route();
    anything();
}
