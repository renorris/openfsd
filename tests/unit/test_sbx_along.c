/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Aircraft that begin in the middle of their flight (sweatbox/fmsalong.c, `add` and
 * `arrivals` with a route, scenarios), around the invented airport of nav_world.h:
 * each way to say where, and that one is there as if it had flown the whole way. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "nav_world.h"
#include "sbx_play.h"
#include "suites.h"
#include "sweatbox/fms.h"
#include "sweatbox/internal.h"
#include "sweatbox/native.h"

#define IN "rte SOKRA UX14 LUMIX LUMI2R XXDB"          /* an arrival, 110 NM long */
#define OUT "rte XXDB LUMI1A LUMIX UX14 SOKRA"         /* a departure */
#define PAST "rte XXDK KUGAN X7 CAV XDB OSTIM XXFA"    /* it flies through */
#define NEAR(a, b, within)                                                                          \
    do {                                                                                            \
        double a_ = (a), b_ = (b);                                                                  \
        t_checks++;                                                                                 \
        if (!(fabs(a_ - b_) <= (within)))                                                           \
            t_fail(__FILE__, __LINE__, #a " is %.2f, want %.2f within %g", a_, b_, (double)(within)); \
    } while (0)

static sbx_sim *world_with(uint64_t seed, int data)
{
    sbx_apt a;
    sbx_sim *s;
    T_EQ_INT(nav_world_apt(&a), 0);
    s = play_start_on(&a, seed);
    sbx_apt_free(&a);
    if (data) {
        const sbx_nav *n = nav_world();
        T_ASSERT(n != NULL);
        sbx_sim_set_nav(s, n, "world");
        sbx_nav_drop(n);
    }
    sbx_sim_set_paused(s, 1);
    return s;
}

static sbx_sim *world(uint64_t seed) { return world_with(seed, 1); }

static sbx_pt place(const sbx_sim *s, const char *fix)
{
    static const sbx_pt field = {NAV_WORLD_LAT, NAV_WORLD_LON};
    sbx_nav_pt q;
    uint32_t i;
    memset(&q, 0, sizeof q);
    T_EQ_INT(sbx_nav_place(sbx_sim_nav(s), fix, field, "XXDB", &q, &i), 0);
    return q.pos;
}

static double nm_from(const sbx_sim *s, const sbx_ac *c, const char *fix) { return sbx_dist_nm(c->pos, place(s, fix)); }

/* The one that was added last. */
static const sbx_ac *newest(const sbx_sim *s)
{
    static const sbx_ac none;
    return s->st.n > 0 ? &s->st.a[s->st.n - 1u].pub : &none;
}

static const char *next_of(const sbx_sim *s, const sbx_ac *c)
{
    static char z[16];
    const ac *q = sim_get((sbx_sim *)(uintptr_t)s, c->id);
    z[0] = '\0';
    if (q != NULL && q->plan != NULL && (size_t)q->fms.leg < q->plan->n)
        fleg_name(&q->plan->v[q->fms.leg], z, sizeof z);
    return z;
}

/* ---- each way to say where ---------------------------------------------------------------------- */

static void test_places(void)
{
    static const struct {
        const char *line, *fix;  /* the place, from that fix, */
        double nm;               /* so far */
        const char *next;        /* it flies there */
        int climbs;              /* 1 up, 0 level, -1 down */
        double least, most;      /* feet */
    } t[] = {
        /* down: before the first fix of its arrival */
        {"add " IN, "LUMIX", 10, "LUMIX", -1, 20000, 26000},
        {"add i l j " IN, "LUMIX", 10, "LUMIX", -1, 20000, 26000},
        {"add b738 " IN, "LUMIX", 10, "LUMIX", -1, 20000, 26000},
        {"add lumi2r " IN, "LUMIX", 0, "DB501", -1, 17000, 24000},
        {"add lumix-20 " IN, "LUMIX", 20, "LUMIX", -1, 22000, 30000},
        {"add lumix+5 " IN, "LUMIX", 5, "DB501", -1, 15000, 22000},
        {"add i l j db501+3 " IN, "DB501", 3, "DB502", -1, 9000, 13100},
        {"add xxdb-60 " IN, "LUMIX", 3.6, "DB501", -1, 15000, 24000},
        {"add xxdb-16 28l " IN, "GERPA", 3.8, "GERPA", -1, 4000, 6500},
        {"add 0% rte N0450F350 SOKRA UX14 LUMIX LUMI2R XXDB", "SOKRA", 0, "LUMIX", -1, 30000, 35000},
        {"add sokra-100 rte N0450F350 SOKRA UX14 LUMIX LUMI2R XXDB", "SOKRA", 100, "SOKRA", 0, 35000, 35000},
        /* up: where its departure ends */
        {"add " OUT, "LUMIX", 0, "SOKRA", 1, 12000, 28000},
        {"add lumix-20 " OUT, "LUMIX", 20, "LUMIX", 1, 9000, 22000},
        {"add xxdb+20 " OUT, "DB403", 6.5, "DB403", 1, 3000, 12000},
        {"add xxdb+80 rte XXDB LUMI1A LUMIX/N0440F240 UX14 SOKRA", "LUMIX", 19.6, "SOKRA", 1, 15000, 24000},
        /* level: through the area */
        {"add 50% " PAST, "OSTIM", 60.6, "XXFA", 0, 34000, 34000},
        {"add xdb rte N0250F190 XXDK KUGAN X7 CAV XDB OSTIM XXFA", "XDB", 0, "OSTIM", 0, 19000, 19000},
        {"add " PAST, "KUGAN", 11.6, "KUGAN", 1, 10000, 25000},
        /* with what is given */
        {"add lumix fl240 " IN, "LUMIX", 0, "DB501", 0, 24000, 24000},
        {"add i l j lumix 9000 b738 " IN, "LUMIX", 0, "DB501", 0, 9000, 9000},
    };
    size_t i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        sbx_sim *s = world(40 + i);
        const sbx_ac *c;
        double h;
        T_CASE(t[i].line);
        OK(0, t[i].line);
        T_EQ_INT((int)s->st.n, 1);
        c = newest(s);
        NEAR(nm_from(s, c, t[i].fix), t[i].nm, 0.25);
        if (t[i].next[0] != '\0')
            T_EQ_STR(next_of(s, c), t[i].next);
        T_ASSERT(t[i].climbs > 0 ? c->vs_fpm > 300 : t[i].climbs < 0 ? c->vs_fpm < 100 : fabs(c->vs_fpm) < 100);
        t_checks++;
        if (!(c->alt_ft >= t[i].least - 1 && c->alt_ft <= t[i].most + 1))
            t_fail(__FILE__, __LINE__, "%s: at %.0f ft", t[i].line, c->alt_ft);
        T_EQ_INT((int)c->lnav, LNAV_ON);
        h = c->hdg;
        if (t[i].next[0] != '\0' && t[i].nm > 1.0) /* on its way there at once */
            NEAR(sbx_angle(sbx_bearing(c->pos, place(s, t[i].next)), h), 0.0, 25.0);
        sbx_sim_free(s);
    }
}

static void test_said(void)
{
    sbx_sim *s = world(70);
    const sbx_ac *c;
    T_CASE("what it says, and what was given");
    OK(0, "add lumix-12 b738 as EIN123 " IN);
    c = newest(s);
    T_EQ_STR(c->callsign, "EIN123");
    T_EQ_STR(c->type, "B738");
    T_EQ_STR(c->arr, "XXDB");
    T_EQ_STR(c->route, "SOKRA UX14 LUMIX LUMI2R"); /* the airports have places of their own in a flight plan */
    T_ASSERT(c->rules == 'I');
    T_EQ_STR(play_said, play_text(TE(sweatbox_answer_added_before), "EIN123", "B738", 12.0, "LUMIX", floor(c->alt_ft / 100.0 + 0.5) * 100.0));
    OK(0, "add lumix 250kt as EIN124/A320 " IN);
    c = newest(s);
    T_EQ_STR(c->type, "A320");
    NEAR(c->ias_kt, 250.0, 1.0);
    T_EQ_STR(play_said, play_text(TE(sweatbox_answer_added_over), "EIN124", "A320", "LUMIX", floor(c->alt_ft / 100.0 + 0.5) * 100.0));
    OK(0, "add lumix-60 14000 via as EIN125 " IN); /* there, and down with the arrival */
    c = newest(s);
    NEAR(c->alt_ft, 14000.0, 1.0);
    T_EQ_INT((int)c->vnav, VNAV_VIA);
    OK(0, "add rte KUGAN X7 CAV"); /* no destination: this airport */
    T_EQ_STR(newest(s)->arr, "XXDB");
    OK(0, "add " PAST);
    T_EQ_STR(newest(s)->dep, "XXDK");
    T_EQ_STR(newest(s)->arr, "XXFA");
    OK(0, "add rte SOKRA NOWHR LUMIX LUMI2R XXDB"); /* the word that it leaves out */
    T_ASSERT(strstr(play_said, "NOWHR") != NULL);
    T_CASE("the types fit the route");
    OK(0, "arrivals xdb 8 5 rte N0110F080 KUGAN X7 CAV XDB OSTIM XXFA");
    {
        size_t i, n = 0;
        for (i = 0; i < s->st.n; i++) {
            const ac *q = &s->st.a[i];
            if (q->pub.cruise_ft == 8000) {
                T_ASSERT(q->t->engine == 'P' && fabs(q->pub.alt_ft - 8000.0) < 1.0);
                n++;
            }
        }
        T_EQ_INT((int)n, 8);
    }
    sbx_sim_free(s);
}

/* ---- as if it had flown there -------------------------------------------------------------------- */

typedef struct {
    sbx_pt pos;
    double alt, kt, hdg;
} sample;

/* On its way until it holds or is gone. Returns how many samples, one each second. */
static size_t fly_on(sbx_sim *s, uint32_t id, sample *v, size_t cap, double *most_turn)
{
    size_t n = 0;
    double h0 = play_at(s, id)->hdg;
    *most_turn = 0.0;
    sbx_sim_set_paused(s, 0);
    for (n = 0; n < cap; n++) {
        const ac *c = sim_get(s, id);
        int i;
        if (c == NULL || c->nav != NAV_FMS || c->fms.hold_n > 0 || c->pub.on_ground || (size_t)c->fms.leg >= c->plan->n || fleg_open(&c->plan->v[c->fms.leg]))
            break;
        v[n].pos = c->pub.pos;
        v[n].alt = c->pub.alt_ft;
        v[n].kt = c->pub.ias_kt;
        v[n].hdg = c->pub.hdg;
        if (n < 60)
            *most_turn = fmax(*most_turn, fabs(sbx_angle(h0, c->pub.hdg)));
        for (i = 0; i < 5; i++)
            play_step(s);
    }
    return n;
}

/* The one that is added there, beside the n samples of the one that flew the whole way. */
static void as_flown(const char *place, const char *route, uint32_t seed, sample *whole, size_t n)
{
    static sample part[9000];
    sample *at = NULL;
    const sbx_ac *c;
    double d = 1e9, turn, most = 0.0;
    size_t i, m;
    char line[200];
    sbx_sim *s = world(seed);
    snprintf(line, sizeof line, "add %s b738 %s", place, route);
    if (play_cmd(s, 0, line) != 0) { /* behind the last fix there is no place */
        T_ASSERT(strtoul(place, NULL, 10) > 60 && s->st.n == 0);
        sbx_sim_free(s);
        return;
    }
    c = newest(s);
    for (i = 0; i < n; i++) {
        double x = sbx_dist_nm(whole[i].pos, c->pos);
        if (x < d && fabs(sbx_angle(whole[i].hdg, c->hdg)) < 60.0) {
            d = x;
            at = &whole[i];
        }
    }
    t_checks++;
    if (at == NULL || d > 0.5 || fabs(at->alt - c->alt_ft) > 700.0 || fabs(at->kt - c->ias_kt) > 15.0 || fabs(sbx_angle(at->hdg, c->hdg)) > 12.0) {
        t_fail(__FILE__, __LINE__, "%s: %.0f ft %.0f kt %.0f deg, not %.0f ft %.0f kt %.0f deg, %.2f NM from there", line, c->alt_ft, c->ias_kt, c->hdg,
               at != NULL ? at->alt : 0.0, at != NULL ? at->kt : 0.0, at != NULL ? at->hdg : 0.0, d);
        sbx_sim_free(s);
        return;
    }
    /* and it goes on as that one does */
    m = fly_on(s, c->id, part, 9000, &turn);
    for (i = 0; i < m && at + i < whole + n && i < 600; i++)
        most = fmax(most, sbx_dist_nm(part[i].pos, at[i].pos));
    t_checks++;
    if (turn > 100.0 || most > 2.0)
        t_fail(__FILE__, __LINE__, "%s: turns %.0f degrees, %.1f NM from the other one", line, turn, most);
    T_ASSERT(play_heard[0] == '\0' || strstr(play_heard, "Cannot") == NULL);
    play_heard[0] = '\0';
    sbx_sim_free(s);
}

static size_t fly_whole(const char *route, uint32_t seed, sample *out, size_t cap)
{
    char line[200];
    double turn;
    size_t n;
    sbx_sim *s = world(seed);
    snprintf(line, sizeof line, "add 0%% b738 %s", route);
    OK(0, line);
    n = fly_on(s, newest(s)->id, out, cap, &turn);
    sbx_sim_free(s);
    T_ASSERT(n > 300);
    return n;
}

static void test_as_flown(void)
{
    static const char *const routes[] = {
        "rte N0450F350 SOKRA UX14 LUMIX LUMI2R XXDB", "rte XXDB LUMI1A LUMIX/N0450F310 UX14 SOKRA", "rte N0450F280 KUGAN X7 CAV XDB OSTIM XXFA",
        "rte N0450F350 TEVKA LUMI2R XXDB", "rte KUGAN CAV BANOR BANO2K XXDB"};
    /* it turns nearly right round at KUGAN and at LUMIX: not on its line for a while, so only behind that */
    static const char *const low = "rte XXDK N0450F350 KUGAN X7 CAV BANOR BANO2K XXDB"; /* it is told how low the arrival goes while it climbs */
    static const char *const back = "rte XXDB LUMI1A LUMIX/N0450F350 OSTIM XXFA";
    static const char *const low_at[] = {"10%", "20%", "30%", "50%", "60%", "70%", "80%"}, *const back_at[] = {"5%", "LUMIX-10", "LUMIX+35", "LUMIX+60", "50%"};
    static sample whole[9000];
    size_t r, k, n;
    T_CASE("anywhere on its route it is as one that flew the whole way");
    for (r = 0; r < sizeof routes / sizeof routes[0]; r++) {
        n = fly_whole(routes[r], (uint32_t)(80 + r), whole, 9000);
        for (k = 1; k < 20; k++) {
            char place[16];
            snprintf(place, sizeof place, "%u%%", (unsigned)k * 5u);
            as_flown(place, routes[r], (uint32_t)(90 + r), whole, n);
        }
    }
    T_CASE("also when it is still climbing where the way down is known, and behind a turn right round");
    n = fly_whole(low, 87, whole, 9000);
    for (k = 0; k < sizeof low_at / sizeof low_at[0]; k++)
        as_flown(low_at[k], low, 97, whole, n);
    n = fly_whole(back, 88, whole, 9000);
    for (k = 0; k < sizeof back_at / sizeof back_at[0]; k++)
        as_flown(back_at[k], back, 98, whole, n);
}

/* What it has filed is between its airports, however the route was written. */
static void test_filed(void)
{
    static const struct {
        const char *line, *dep, *route, *arr;
    } v[] = {{"add rte XXDK KUGAN X7 CAV XDB OSTIM XXFA", "XXDK", "KUGAN X7 CAV XDB OSTIM", "XXFA"},
             {"add lumix rte xxdb lumi1a lumix ux14 sokra", "XXDB", "LUMI1A LUMIX UX14 SOKRA", ""},
             {"add i l j cav 9000 b738 rte cav x7 kugan xxfa", "", "CAV X7 KUGAN", "XXFA"},
             {"add lumix rte SOKRA UX14 LUMIX LUMI2R XXDB", "", "SOKRA UX14 LUMIX LUMI2R", "XXDB"},
             {"add 40% rte xxdb xxfa", "XXDB", "DCT", "XXFA"}, /* nothing between them: straight there */
             {"add 40% rte xxfa dct xxdb", "XXFA", "DCT", "XXDB"},
             {"add 40% rte xxfa n0450f350 xxdb", "XXFA", "N0450F350", "XXDB"}};
    size_t i;
    T_CASE("the route that is filed is what lies between the airports");
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        sbx_sim *s = world((uint32_t)(320 + i));
        OK(0, v[i].line);
        T_EQ_STR(newest(s)->route, v[i].route);
        if (v[i].dep[0] != '\0')
            T_EQ_STR(newest(s)->dep, v[i].dep);
        if (v[i].arr[0] != '\0')
            T_EQ_STR(newest(s)->arr, v[i].arr);
        sbx_sim_free(s);
    }
}

/* The first level in a route is the one it has filed, wherever that stands. A second one counts from its fix on. */
static void test_filed_level(void)
{
    static const struct {
        const char *line;
        int ft;
    } v[] = {{"add 0% rte XXDB LUMI1A LUMIX/N0450F360 UX14 SOKRA", 36000},
             {"add lumix-10 rte XXDB LUMI1A LUMIX/N0450F360 UX14 SOKRA", 36000},
             {"add lumix+10 rte XXDB LUMI1A LUMIX/N0450F360 UX14 SOKRA", 36000},
             {"add lumix-10 rte N0450F310 XXDB LUMI1A LUMIX/N0450F360 UX14 SOKRA", 31000},
             {"add lumix+10 rte N0450F310 XXDB LUMI1A LUMIX/N0450F360 UX14 SOKRA", 36000},
             {"add lumix-10 rte XXDB LUMI1A LUMIX UX14 SOKRA", 34000}};
    size_t i;
    T_CASE("the level that a route has filed");
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        sbx_sim *s = world((uint32_t)(300 + i));
        OK(0, v[i].line);
        T_EQ_INT(newest(s)->cruise_ft, v[i].ft);
        sbx_sim_free(s);
    }
    { /* and who flies there is one for that level */
        sbx_sim *s = world(310);
        OK(0, "add lumix rte XXDB LUMI1A LUMIX/N0260F160 SOKRA");
        T_ASSERT(sbx_type_find(newest(s)->type) != NULL && sbx_type_find(newest(s)->type)->engine == 'T');
        sbx_sim_free(s);
    }
}

static void test_limits(void)
{
    static const char *const from[] = {"lumix-30", "lumix", "db501-15", "db501-8", "db501-2", "db502-10"};
    size_t i;
    T_CASE("the limits of the arrival are kept from any place on it");
    for (i = 0; i < sizeof from / sizeof from[0]; i++) {
        char line[120];
        sbx_sim *s = world(100 + i);
        uint32_t id;
        int k, seen = 0;
        snprintf(line, sizeof line, "add %s 28l a320 %s", from[i], IN);
        OK(0, line);
        id = newest(s)->id;
        sbx_sim_set_paused(s, 0);
        for (k = 0; k < 9000 && sbx_sim_get(s, id) != NULL; k++) {
            const sbx_ac *c = play_at(s, id);
            if (nm_from(s, c, "DB501") < 0.6 && (seen & 1) == 0) {
                T_ASSERT(c->alt_ft > 9880.0 && c->alt_ft < 13120.0 && c->ias_kt < 340.0);
                seen |= 1;
            }
            if (nm_from(s, c, "DB503") < 0.8 && (seen & 2) == 0) {
                T_ASSERT(c->alt_ft > 4880.0 && c->alt_ft < 7120.0);
                seen |= 2;
            }
            if (nm_from(s, c, "GERPA") < 0.8 && (seen & 4) == 0) {
                T_ASSERT(c->alt_ft > 3880.0 && c->alt_ft < 4250.0);
                seen |= 4;
            }
            play_step(s);
        }
        T_ASSERT((seen & 6) == 6 && (i == 5 || (seen & 1)));
        sbx_sim_free(s);
    }
}

/* ---- several --------------------------------------------------------------------------------------- */

/* The nearest two in the air that are at about one altitude: miles. */
static double nearest_two(const sbx_sim *s, double ft)
{
    double d = 1e9;
    size_t i, k;
    for (i = 0; i < s->st.n; i++)
        for (k = 0; k < i; k++)
            if (!s->st.a[i].pub.on_ground && !s->st.a[k].pub.on_ground && fabs(s->st.a[i].pub.alt_ft - s->st.a[k].pub.alt_ft) < ft)
                d = fmin(d, sbx_dist_nm(s->st.a[i].pub.pos, s->st.a[k].pub.pos));
    return d;
}

static void test_streams(void)
{
    static const char *const mix[] = {"add rte N0450F330 LUMIX CAV BANOR", "add rte N0450F330 KUGAN CAV XDB OSTIM", "add 30% rte N0450F330 BANOR CAV LUMIX",
                                      "add lumix-9 " IN, "add tevka rte TEVKA LUMI2R XXDB", "arrivals 3 6 rte TEVKA LUMI2R XXDB", "add " IN, "arrivals 4 5 " IN,
                                      "add 40% rte N0450F330 LUMIX CAV BANOR", "add xxdb-60 " IN};
    sbx_sim *s = world(120);
    size_t i, k;
    T_CASE("a stream of arrivals");
    OK(0, "arrivals 5 8 " IN);
    T_EQ_INT((int)s->st.n, 5);
    for (i = 0; i < 5; i++) {
        const sbx_ac *c = &s->st.a[i].pub;
        NEAR(nm_from(s, c, "LUMIX"), 10.0 + 8.0 * (double)i, 0.3);
        T_ASSERT(i == 0 || c->alt_ft >= s->st.a[i - 1u].pub.alt_ft - 1500.0);
        T_ASSERT(sbx_type_find(c->type) != NULL);
        for (k = 0; k < i; k++)
            T_ASSERT(strcmp(c->callsign, s->st.a[k].pub.callsign) != 0);
    }
    OK(0, "arrivals lumix-10 3 8 " IN); /* the next ones get in line behind them */
    T_EQ_INT((int)s->st.n, 8);
    NEAR(nm_from(s, &s->st.a[5].pub, "LUMIX"), 10.0 + 8.0 * 5.0, 0.3);
    T_ASSERT(play_like(play_said, TE(sweatbox_notice_moved_back)));
    sbx_sim_free(s);

    T_CASE("callsigns and types that somebody chose");
    s = world(121);
    OK(0, "arrivals lumix 3 8 fl180 as RYR1/B738,RYR2/B38M,EIN3 " IN);
    T_EQ_INT((int)s->st.n, 3);
    T_EQ_STR(s->st.a[0].pub.callsign, "RYR1");
    T_EQ_STR(s->st.a[1].pub.type, "B38M");
    T_EQ_STR(s->st.a[2].pub.callsign, "EIN3");
    NEAR(s->st.a[2].pub.alt_ft, 18000.0, 1.0);
    NO(0, "add as RYR1 " IN, play_text(TE(sweatbox_refused_callsign_taken), "RYR1"));
    sbx_sim_free(s);

    T_CASE("through the area, out of the airport, and more than there is room for");
    s = world(122);
    OK(0, "arrivals xdb 4 10 rte N0450F330 XXDK KUGAN X7 CAV XDB OSTIM XXFA");
    for (i = 0; i < s->st.n; i++)
        NEAR(s->st.a[i].pub.alt_ft, 33000.0, 1.0);
    T_EQ_INT((int)s->st.n, 4);
    OK(0, "arrivals 50 12 " OUT);
    T_ASSERT(s->st.n > 7 && s->st.n < 12);
    T_ASSERT(play_like(play_said, TE(sweatbox_fms_no_more_room)));
    sbx_sim_free(s);

    T_CASE("nobody begins where another one is");
    s = world(123);
    for (i = 0; i < sizeof mix / sizeof mix[0]; i++) {
        OK(0, mix[i]);
        T_ASSERT(nearest_two(s, 890.0) > 2.9);
    }
    for (i = 0; i < 12; i++) {
        OK(0, "add i l j lumix 9000");
        T_ASSERT(i > 0 || nearest_two(s, 890.0) > 2.9);
    }
    sbx_sim_free(s);
}

/* ---- what is wrong --------------------------------------------------------------------------------- */

static void test_wrong(void)
{
    static const char *const need[] = {"add " IN, "add lumix-20 " IN, "add i l j lumix-20 " IN, "arrivals 5 " IN, "arrivals lumix 5 8 " IN};
    sbx_sim *s = world(140);
    size_t i;
    T_CASE("what is wrong with a place, and how to say it");
#define NOT_ON(line, name)                                                       \
    do {                                                                         \
        T_ASSERT(play_cmd(s, 0, line) != 0);                                     \
        T_EQ_STR(play_said, play_text(TE(sweatbox_fms_not_on_route), (name)));   \
    } while (0)
    NOT_ON("add nosuch-20 " IN, "NOSUCH");
    NOT_ON("add banor " IN, "BANOR"); /* there is one, but not on the way */
    NOT_ON("add banor-5 " IN, "BANOR");
    NOT_ON("add 140% " IN, "140%");
    NOT_ON("arrivals banor 4 " IN, "BANOR");
#undef NOT_ON
    NO(0, "add sokra-300 " IN, TE(sweatbox_fms_too_far_before));
    NO(0, "add 100% " IN, TE(sweatbox_fms_route_ends));
    NO(0, "add xxdb+1 " OUT, TE(sweatbox_fms_still_taking_off));
    NO(0, "add rte QQQQQ RRRRR", play_text(TE(sweatbox_fms_nothing_known), "QQQQQ RRRRR"));
    NO(0, "add rte", TE(sweatbox_fms_empty_route));
    NO(0, "arrivals 5 rte", TE(sweatbox_fms_empty_route));
    NO(0, "add v s p lumix " IN, TE(sweatbox_refused_route_rules));
    NO(0, "add lumix-5 what is " IN, play_text(TE(sweatbox_refused_route_add), "what"));
    NO(0, "add lumix-5 200 " "300 " IN, play_text(TE(sweatbox_refused_route_add), "300"));
    NO(0, "add lumix 300 ft" " " IN, "");
    NO(0, "add as " IN, "");
    NO(0, "add as TOOLONGCALLSIGN " IN, "");
    NO(0, "arrivals " IN, TE(sweatbox_refused_route_count));
    NO(0, "arrivals 99 " IN, TE(sweatbox_refused_route_count));
    NO(0, "arrivals lumix 3 80 " IN, TE(sweatbox_refused_route_gap));
    NO(0, "arrivals lumix 3 8 jjt what " IN, play_text(TE(sweatbox_refused_route_arrivals), "what"));
    T_EQ_INT((int)s->st.n, 0);
    sbx_sim_free(s);
    T_CASE("without navigation data: what it needs");
    s = world_with(141, 0);
    for (i = 0; i < sizeof need / sizeof need[0]; i++)
        NO(0, need[i], TE(sweatbox_refused_route_no_data));
    OK(0, "add i l j @S1 b738 rte LUMI1A LUMIX"); /* on a stand it only files that */
    OK(0, "add i l j 28r 12 b738");
    sbx_sim_free(s);
}

static void test_groups(void)
{
    char fix[12];
    double kt, ft;
    const char *p = "XXDB LUMI1A LUMIX/N0440F240 UX14 SOKRA/M082F390 CAV/K0830S1130 BANOR N0110A085 ZZ/28L";
    T_CASE("speeds and levels in a route");
#define NEXT(name, k, f)                          \
    p = fms_route_level(p, fix, &kt, &ft);        \
    T_ASSERT(p != NULL);                          \
    if (p == NULL)                                \
        return;                                   \
    T_EQ_STR(fix, name);                          \
    NEAR(kt, k, 1.0);                             \
    NEAR(ft, f, 0.1)
    NEXT("LUMIX", 440, 24000);
    NEXT("SOKRA", 471.5, 39000);
    NEXT("CAV", 448, 37000);
    NEXT("", 110, 8500);
    T_ASSERT(fms_route_level(p, fix, &kt, &ft) == NULL);
#undef NEXT
}

/* ---- scenarios, and a saved session ------------------------------------------------------------------- */

static void test_scenario(void)
{
#define AC(cs, at, plan, more) "{\"callsign\":\"" cs "\",\"type\":\"B738\",\"at\":" at ",\"plan\":{\"rules\":\"IFR\"," plan "}" more "}"
#define ARR "\"to\":\"XXDB\",\"altitude\":35000,\"route\":\"SOKRA UX14 LUMIX LUMI2R\""
    static const char TEXT[] = "{\"format\":\"openfsd scenario\",\"version\":1,\"airport\":\"XXDB\",\"aircraft\":["
        AC("EIN1", "{\"fix\":\"lumix\",\"beyond\":5}", ARR, "") ","
        AC("EIN2", "{\"fix\":\"XXDB\",\"distance\":100}", ARR, "") ","
        AC("EIN3", "{\"route\":0,\"altitude\":31000}", ARR, "") ","
        AC("EIN4", "{\"fix\":\"lumix\",\"beyond\":5}", ARR, "") ","
        AC("EIN5", "{\"route\":40}", "\"to\":\"XXDB\"", "") ","
        AC("EIN6", "{\"route\":35}", "\"from\":\"XXDK\",\"to\":\"XXFA\",\"altitude\":33000,\"route\":\"KUGAN X7 CAV XDB OSTIM\"", ",\"after\":30") "]}";
#undef AC
#undef ARR
    sbx_sim *s = world(150), *b;
    sbx_air a, back;
    sbx_issues is;
    buf out;
    char err[300];
    const sbx_ac *c;
    T_CASE("a scenario with aircraft in the middle of a flight");
    sbx_issues_init(&is);
    T_EQ_INT(sbx_scenario_read(slice_cstr(TEXT), &a, &is, NULL), 0);
    T_ASSERT(is.n == 0 && a.n == 6);
    T_ASSERT(a.e[0].ac.at == SBX_AT_FIX && fabs(a.e[0].ac.at_nm + 5.0) < 1e-9);
    T_ASSERT(a.e[2].ac.at == SBX_AT_ROUTE && a.e[2].ac.have_alt && !a.e[4].ac.have_alt);
    buf_init(&out, 100000);
    T_EQ_INT(sbx_scenario_write(&a, &out), 0);
    T_EQ_INT(sbx_scenario_read(buf_slice(&out), &back, &is, NULL), 0);
    T_ASSERT(sbx_air_equal(&a, &back));
    back.e[0].ac.at_nm = 5.0;
    T_ASSERT(!sbx_air_equal(&a, &back));
    sbx_air_free(&back);
    buf_free(&out);
    play_heard[0] = '\0';
    T_EQ_INT(sbx_sim_add_scenario(s, &a, &is), 5);
    T_EQ_INT((int)is.n, 2); /* EIN4 begins further back, and EIN5 has no route */
    c = sbx_sim_find(s, "EIN1");
    T_ASSERT(c != NULL && sbx_sim_find(s, "EIN2") != NULL && sbx_sim_find(s, "EIN3") != NULL && sbx_sim_find(s, "EIN4") != NULL);
    T_ASSERT(sbx_sim_find(s, "EIN5") == NULL);
    if (c != NULL) {
        NEAR(nm_from(s, c, "LUMIX"), 5.0, 0.1);
        T_EQ_STR(next_of(s, c), "DB501");
        T_ASSERT(c->alt_ft > 14000.0 && c->alt_ft < 22000.0);
        NEAR(nm_from(s, sbx_sim_find(s, "EIN4"), "LUMIX"), 0.0, 0.1); /* five miles behind it */
        NEAR(nm_from(s, sbx_sim_find(s, "EIN2"), "SOKRA"), 13.6, 1.0);
        NEAR(sbx_sim_find(s, "EIN3")->alt_ft, 31000.0, 1.0);
    }
    T_CASE("one that is still to come, in a saved session");
    buf_init(&out, 1u << 20);
    T_EQ_INT(sbx_sim_save(s, &out), 0);
    T_ASSERT(strstr((const char *)out.p, "\nwait.route ") != NULL);
    b = world(151);
    T_EQ_INT(sbx_sim_load(b, buf_slice(&out), err, sizeof err), 0);
    sbx_sim_set_paused(b, 0);
    play_run(b, 31.0);
    c = sbx_sim_find(b, "EIN6");
    T_ASSERT(c != NULL);
    if (c != NULL) {
        NEAR(c->alt_ft, 33000.0, 50.0);
        T_EQ_STR(next_of(b, c), "OSTIM");
    }
    buf_free(&out);
    sbx_sim_free(b);
    sbx_air_free(&a);
    sbx_issues_free(&is);
    sbx_sim_free(s);
}

/* The way as the map shows it: its miles are those that `add` counts. */
static void test_way(void)
{
    static const char *const ROUTE[] = {IN, OUT, PAST};
    static sbx_along w;
    size_t r, i;
    T_CASE("the whole way of a plan");
    for (r = 0; r < 3; r++) {
        sbx_sim *s = world(170 + r);
        char line[200];
        size_t named = 0;
        uint32_t id;
        snprintf(line, sizeof line, "add 50%% %s", ROUTE[r]);
        T_EQ_INT(play_cmd(s, 0, line), 0);
        id = newest(s)->id;
        T_EQ_INT(sbx_sim_along(s, id, &w), 1);
        T_ASSERT(w.n > 2 && w.least > -251.0 && w.least < w.most && w.most <= w.all + 0.01 && w.at > w.least && w.at < w.most);
        NEAR(w.at, w.all / 2.0, 3.0);
        for (i = 1; i < w.n; i++)
            T_ASSERT(w.p[i].nm >= w.p[i - 1u].nm - 1e-6);
        for (i = 0; i < w.n; i++) { /* one added at each fix is there, and that many miles along */
            static sbx_along v;
            const sbx_ac *c;
            if (w.p[i].name[0] == '\0' || w.p[i].nm < w.least || w.p[i].nm > w.most)
                continue;
            named++;
            sbx_sim_delete_all(s);
            snprintf(line, sizeof line, "add %s %s", w.p[i].name, ROUTE[r]);
            T_EQ_INT(play_cmd(s, 0, line), 0);
            c = newest(s);
            T_EQ_INT(sbx_sim_along(s, c->id, &v), 1);
            NEAR(v.at, w.p[i].nm, 0.3);
            T_ASSERT(sbx_dist_nm(c->pos, w.p[i].pos) < 1.5); /* a turn cuts the corner */
        }
        T_ASSERT(named >= 3);
        sbx_sim_free(s);
    }
    T_CASE("without a plan there is none");
    {
        sbx_sim *s = world(180);
        T_EQ_INT(play_cmd(s, 0, "add i l j 28r 8"), 0);
        T_EQ_INT(sbx_sim_along(s, newest(s)->id, &w), 0);
        T_EQ_INT(sbx_sim_along(s, 9999, &w), 0);
        sbx_sim_free(s);
    }
}

/* Whoever climbs or descends takes room above and below, too. */
static void test_climbing(void)
{
    sbx_sim *s = world(190);
    const sbx_ac *a, *b;
    T_CASE("behind one that climbs");
    T_EQ_INT(play_cmd(s, 0, "add kugan-12 as EIN1/A21N " PAST), 0);
    T_EQ_INT(play_cmd(s, 0, "add kugan-12 as EIN2/A333 " PAST), 0);
    a = sbx_sim_find(s, "EIN1");
    b = sbx_sim_find(s, "EIN2");
    T_ASSERT(a != NULL && b != NULL && a->vs_fpm > 500.0);
    if (a != NULL && b != NULL)
        NEAR(sbx_dist_nm(a->pos, b->pos), 5.0, 0.3);
    T_CASE("but not from one that goes away from it");
    T_EQ_INT(play_cmd(s, 0, "add kugan-12 as EIN4/A333 8000 " PAST), 0);
    b = sbx_sim_find(s, "EIN4");
    T_ASSERT(a != NULL && b != NULL && fabs(b->alt_ft - 8000.0) < 1.0);
    if (a != NULL && b != NULL)
        T_ASSERT(sbx_dist_nm(a->pos, b->pos) < 0.3);
    T_CASE("the top altitude of a departure does not stop one that is on its way");
    T_EQ_INT(play_cmd(s, 0, "topalt lumi 6000"), 0);
    T_EQ_INT(play_cmd(s, 0, "add xxdb+20 as EIN5/A320 " OUT), 0);
    a = sbx_sim_find(s, "EIN5");
    T_ASSERT(a != NULL);
    if (a != NULL) {
        uint32_t id = a->id;
        sbx_sim_set_paused(s, 0);
        play_run(s, 420.0);
        T_ASSERT(play_at(s, id)->alt_ft > 15000.0);
        sbx_sim_set_paused(s, 1);
    }
    T_CASE("nobody climbs on the way down");
    T_EQ_INT(play_cmd(s, 0, "add lumix as EIN3/A21N rte N0450F330 SOKRA UX14 LUMIX LUMI2R XXDB"), 0);
    a = sbx_sim_find(s, "EIN3");
    T_ASSERT(a != NULL && a->vs_fpm <= 0.0 && a->want_alt < a->alt_ft);
    sbx_sim_free(s);
}

void suite_sbx_along(void)
{
    test_places();
    test_said();
    test_as_flown();
    test_filed();
    test_filed_level();
    test_limits();
    test_streams();
    test_wrong();
    test_groups();
    test_scenario();
    test_way();
    test_climbing();
}
