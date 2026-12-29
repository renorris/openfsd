/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Flying by navigation data (fms.h): every kind of leg, procedures, holds,
 * approaches to the touchdown, and that nothing changes for who has no plan. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "fms_fly.h"
#include "nav_world.h"
#include "suites.h"

/* ---- without navigation data ---------------------------------------------------- */

static uint64_t mix(uint64_t h, double v, double unit)
{
    int64_t k = (int64_t)floor(v / unit + 0.5);
    h ^= (uint64_t)k;
    h *= UINT64_C(0x100000001b3);
    return h ^ (h >> 29);
}

/* A day at the airport as it was before there were flight plans: what every aircraft does, second by second, and where some of
 * them were then. Another way to fly without a plan needs new numbers here. */
static uint64_t digest(void)
{
    static const struct {
        int at;              /* second */
        int who;             /* index of coming */
        const char *line;
    } todo[] = {
        {0, 0, "app 28L"},        {0, 1, "fh 90"},        {0, 2, "eld 28R"},     {0, 3, "erb 28L"},   {0, 4, "dct 28R"},
        {0, 5, "ef 10R"},         {30, 1, "cm 3000"},     {60, 1, "spd 210"},    {90, 1, "tl 280"},   {120, 4, "orbit l"},
        {180, 1, "app 28L"},      {200, 2, "tg"},         {240, 4, "fph"},       {260, 4, "cm 2500"}, {300, 4, "erd 28L"},
        {320, 3, "ga"},           {250, 5, "mrs 1"},      {260, 0, "la"},        {600, 2, "ext"},     {620, 2, "td"},
        {420, 3, "ml3"},          {760, 6, "cm 6000"},    {780, 6, "tr 200"},    {900, 6, "dct 28L"}, {1000, 6, "app 28L"},
        {1100, 7, "eld 28L"},     {1300, 7, "msa"},       {1300, 6, "ga"},
        {5, 8, "taxi 28L"},       {6, 8, "cto"},          {900, 8, "tl 180"},    {5, 9, "taxi 28R"},   {8, 9, "cto 200"},  {400, 9, "cross 16"},
        {1000, 9, "cm 9000"},     {9, 10, "taxi 28L"},    {700, 10, "ctomlt"},
    };
    static const struct {
        int at, who;
        double lat, lon, alt;
    } WAS[] = {
        {399, 0, 53.4227, -6.2978, 611}, {399, 1, 53.2111, -6.3088, 3004}, {399, 2, 53.4299, -6.2060, 644},
        {399, 3, 53.4331, -6.3157, 1200}, {399, 4, 53.4773, -6.5538, 1472}, {399, 5, 53.4210, -6.2630, 242},
        {399, 6, 53.5743, -6.0190, 15000}, {399, 7, 53.5450, -6.2656, 2500}, {399, 8, 53.4273, -6.3794, 3074},
        {399, 9, 53.4349, -6.2616, 242}, {1199, 0, 53.4226, -6.3010, 710}, {1199, 1, 53.4225, -6.2898, 242},
        {1199, 2, 53.4203, -6.2075, 839}, {1199, 3, 53.4220, -6.2707, 242}, {1199, 4, 53.4230, -6.2900, 242},
        {1199, 5, 53.4211, -6.2537, 242}, {1199, 6, 53.3839, -6.1254, 2606}, {1199, 7, 54.0816, -6.3400, 1200},
        {1199, 8, 53.1566, -7.3957, 4000}, {1199, 9, 52.9128, -6.5863, 9000}, {2399, 0, 53.3889, -6.2015, 1200},
        {2399, 1, 53.4225, -6.2898, 242}, {2399, 2, 53.4243, -6.2068, 758}, {2399, 3, 53.4220, -6.2707, 242},
        {2399, 4, 53.4230, -6.2900, 242}, {2399, 5, 53.4211, -6.2537, 242}, {2399, 6, 53.4224, -6.2896, 242},
        {2399, 7, 53.4224, -6.2797, 242}, {2399, 8, 51.7691, -7.3360, 4000}, {2399, 9, 51.5966, -7.3058, 9000},
    };
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    sbx_sim *s = play_start(7);
    uint32_t id[11];
    size_t i, k;
    int t, j;
    id[0] = play_add(s, "i l j -90 18 5000");
    id[1] = play_add(s, "i h j -200 30 9000");
    id[2] = play_add(s, "v s p -10 8 2000");
    id[3] = play_add(s, "v m t -140 10 3000");
    id[4] = play_add(s, "i s j -300 20 6000");
    id[5] = play_add(s, "i l t -270 16 4000");
    id[6] = play_add(s, "i l j -45 40 15000");
    id[7] = play_add(s, "v s p -180 12 2500");
    id[8] = play_add(s, "i l j @101 A320");
    id[9] = play_add(s, "i l j @203 A320");
    id[10] = play_add(s, "v s p @GA1 C172");
    for (k = 0; k < s->st.n; k++)
        s->st.a[k].pilot = 0; /* all taxi as fast as is usual, as then */
    for (t = 0; t < 2400; t++) {
        for (i = 0; i < sizeof todo / sizeof todo[0]; i++)
            if (todo[i].at == t)
                h = mix(h, play_cmd(s, id[todo[i].who], todo[i].line), 1.0);
        for (j = 0; j < 5; j++)
            sbx_sim_step(s);
        for (i = 0; i < sizeof WAS / sizeof WAS[0]; i++)
            if (WAS[i].at == t) {
                const sbx_ac *c = play_at(s, id[WAS[i].who]);
                sbx_pt p;
                p.lat = WAS[i].lat;
                p.lon = WAS[i].lon;
                T_ASSERT(sbx_dist_nm(c->pos, p) < 0.15 && fabs(c->alt_ft - WAS[i].alt) < 80.0);
            }
        for (k = 0; k < sbx_sim_count(s); k++) {
            const sbx_ac *c = sbx_sim_at(s, k);
            h = mix(h, c->pos.lat, 1e-5);
            h = mix(h, c->pos.lon, 1e-5);
            h = mix(h, c->alt_ft, 1.0);
            h = mix(h, c->hdg, 0.1);
            h = mix(h, c->gs_kt, 0.1);
            h = mix(h, c->bank, 0.1);
            h = mix(h, c->st, 1.0);
        }
    }
    sbx_sim_free(s);
    return h;
}

static void as_before(void)
{
    uint64_t h = digest();
#if defined(__APPLE__) && defined(__aarch64__) /* the last digits depend on the machine and its sin() */
    T_ASSERT(h == UINT64_C(0x6cbec5690e51da29)); /* in the air as before there were any plans; since then two turn and one stops otherwise on the ground */
#else
    T_ASSERT(h == digest());
#endif
}

/* ---- what a plan is made of ------------------------------------------------------- */

static fms_answer said;      /* of the last call */

/* Done, or refused with that sentence, and then nothing is different. */
#define DOES(call)                                                                                 \
    do {                                                                                           \
        memset(&said, 0, sizeof said);                                                             \
        t_checks++;                                                                                \
        if ((call) != 0)                                                                           \
            t_fail(__FILE__, __LINE__, "%s: %s", #call, said.err);                                 \
    } while (0)
#define REFUSES(call, why)                                                                         \
    do {                                                                                           \
        const fplan *had_ = c->plan;                                                               \
        fmsstate was_ = c->fms;                                                                    \
        int nav_ = c->nav;                                                                         \
        memset(&said, 0, sizeof said);                                                             \
        t_checks++;                                                                                \
        if ((call) == 0)                                                                           \
            t_fail(__FILE__, __LINE__, "%s was done", #call);                                      \
        else if (!play_like(said.err, (why)))                                                      \
            t_fail(__FILE__, __LINE__, "%s: \"%s\", want \"%s\"", #call, said.err, (why));         \
        else if (c->plan != had_ || c->nav != nav_ || memcmp(&was_, &c->fms, sizeof was_) != 0)    \
            t_fail(__FILE__, __LINE__, "%s was refused, but it changed something", #call);         \
    } while (0)

/* The legs of its plan in a line: "(3000) DB401 DB402 | LUMIX", | where nothing leads on. */
static const char *legs(const ac *c)
{
    static char out[600];
    size_t i, n = 0;
    out[0] = '\0';
    for (i = 0; c->plan != NULL && i < c->plan->n && n + 30u < sizeof out; i++) {
        char z[16];
        fleg_name(&c->plan->v[i], z, sizeof z);
        n += (size_t)snprintf(out + n, sizeof out - n, "%s%s%s", i > 0 ? " " : "", z, c->plan->v[i].gap ? " |" : "");
    }
    return out;
}

static sbx_pt over_the_field(void)
{
    sbx_pt p;
    p.lat = NAV_WORLD_LAT;
    p.lon = NAV_WORLD_LON;
    return p;
}

static ac *flying(sbx_sim *s) { return fly_ac(s, "A320", sbx_offset(over_the_field(), 285, 80), 24000, 105, 300); }

static const char *route_of(sbx_sim *s, ac *c, const char *route)
{
    static char out[300];
    memset(&said, 0, sizeof said);
    if (fms_route(s, c, route, NULL, NULL, &said) != 0)
        return said.err;
    fms_route_text(c->plan, 0, out, sizeof out);
    return out;
}

static void routes(void)
{
    sbx_sim *s = fly_world();
    ac *c = flying(s);
    /* a whole one, with everything a filed route has in it */
    T_EQ_STR(route_of(s, c, "XXDB/28L LUMI1A LUMIX/N0450F350 UX14 BANOR DCT PELIX YYLO"), "LUMI1A.LUMIX UX14 BANOR PELIX");
    T_ASSERT(play_like(said.note, play_text(TE(sweatbox_fms_no_destination), "YYLO")));
    T_EQ_STR(legs(c), "(800) DB401 DB402 DB403 LUMIX CAV BANOR PELIX");
    T_EQ_STR(c->plan->dep, "XXDB");
    T_EQ_STR(c->plan->arr, "YYLO");
    T_EQ_STR(c->plan->sid, "LUMI1A");
    T_EQ_STR(c->plan->sid_trans, "LUMIX");
    T_EQ_STR(c->plan->rwy_dep, "28L");
    T_EQ_INT(fms_lnav(c), LNAV_ON);
    /* a transition behind a dot, in front of one; small letters; an arrival with its runway */
    T_EQ_STR(route_of(s, c, "lumix.lumi2r/28r xxdb"), "LUMIX.LUMI2R");
    T_EQ_STR(legs(c), "LUMIX DB501 DB502 DB503 GERPA");
    T_EQ_STR(c->plan->rwy_arr, "28R");
    route_of(s, c, "XXDB LUMI1A.TEVKA/28R");
    T_EQ_STR(legs(c), "(800) DB401 DB402 DB403 TEVKA");
    /* the same name of another issue */
    route_of(s, c, "XXDB LUMI7A/28R LUMIX");
    T_EQ_STR(c->plan->sid, "LUMI1A");
    /* airways, one after the other, from where they meet */
    route_of(s, c, "TEVKA X21 XDB X7 KUGAN");
    T_EQ_STR(legs(c), "TEVKA XDB CAV KUGAN");
    route_of(s, c, "TEVKA X21 X7 CAV");
    T_EQ_STR(legs(c), "TEVKA XDB CAV");
    route_of(s, c, "LUMIX N0480F370 DCT UX14 BANOR UX14 PELIX M082F390");
    T_EQ_STR(legs(c), "LUMIX CAV BANOR PELIX");
    T_EQ_STR(said.note, "");
    /* places without a name */
    route_of(s, c, "LUMIX 5330N00630W XDB090020 53.2/-5.1 BANOR");
    T_EQ_INT((long long)c->plan->n, 5);
    T_ASSERT(sbx_dist_nm(c->plan->v[1].fix.pos, over_the_field()) < 12.0);
    T_ASSERT(fabs(sbx_dist_nm(c->plan->v[2].fix.pos, fly_pt(s, "XDB").pos) - 20.0) < 0.01);
    T_ASSERT(fabs(sbx_bearing(fly_pt(s, "XDB").pos, c->plan->v[2].fix.pos) - 87.0) < 0.2);
    T_ASSERT(fabs(c->plan->v[3].fix.pos.lon + 5.1) < 1e-6);
    /* what nobody knows is left out, and told */
    route_of(s, c, "LUMIX QQQQQ UZ99 BANOR");
    T_EQ_STR(legs(c), "LUMIX BANOR");
    T_ASSERT(play_like(said.note, play_text(TE(sweatbox_fms_left_out), "QQQQQ UZ99")));
    /* an airway that does not lead there: straight */
    route_of(s, c, "LUMIX X21 BANOR");
    T_EQ_STR(legs(c), "LUMIX BANOR");
    T_ASSERT(play_like(said.note, play_text(TE(sweatbox_fms_left_out), "X21")));
    REFUSES(fms_route(s, c, "QQQQQ", NULL, NULL, &said), play_text(TE(sweatbox_fms_nothing_known), "QQQQQ"));
    REFUSES(fms_route(s, c, "DCT N0450F350", NULL, NULL, &said), TE(sweatbox_fms_empty_route));
    REFUSES(fms_route(s, c, "", NULL, NULL, &said), TE(sweatbox_fms_empty_route));
    /* no longer than it may be */
    {
        char *many = malloc(8000);
        size_t n = 0;
        int i;
        for (i = 0; i < 300; i++)
            n += (size_t)snprintf(many + n, 8000 - n, "%s ", i % 2 ? "LUMIX" : "BANOR");
        REFUSES(fms_route(s, c, many, NULL, NULL, &said), TE(sweatbox_fms_too_long));
        free(many);
    }
    fms_forget(s, c);
    T_ASSERT(c->plan == NULL && fms_lnav(c) == LNAV_OFF);
    T_EQ_INT((int)c->pub.want_hdg >= 0, 1);
    sbx_sim_set_nav(s, NULL, "");
    REFUSES(fms_route(s, c, "LUMIX BANOR", NULL, NULL, &said), TE(sweatbox_fms_no_data));
    REFUSES(fms_direct(s, c, "LUMIX", -1, &said), TE(sweatbox_fms_no_data));
    REFUSES(fms_approach(s, c, "28L", NULL, 1, &said), TE(sweatbox_fms_no_data));
    REFUSES(fms_skip(s, c, "LUMIX", &said), TE(sweatbox_fms_no_plan));
    sbx_sim_free(s);
}

/* Straight to, by way of, without: changes on the way. */
static void changes(void)
{
    sbx_sim *s = fly_world();
    ac *c = flying(s);
    size_t before;
    route_of(s, c, "LUMIX DB501 XDB BANOR PELIX");
    T_EQ_INT(c->fms.leg, 0);
    DOES(fms_direct(s, c, "xdb", -1, &said));
    T_EQ_INT(c->fms.leg, 2);
    T_EQ_INT(c->fms.how, FHOW_DIRECT);
    DOES(fms_direct(s, c, "XDB", 60, &said)); /* on a course of 060 to it */
    T_EQ_INT(c->fms.how, FHOW_COURSE);
    T_ASSERT(fabs(c->fms.crs - 57.0) < 0.01);
    REFUSES(fms_direct(s, c, "QQQQQ", -1, &said), play_text(TE(sweatbox_fms_no_fix), "QQQQQ"));
    REFUSES(fms_direct(s, c, "", -1, &said), TE(sweatbox_fms_which_fix));
    REFUSES(fms_direct(s, c, NULL, -1, &said), TE(sweatbox_fms_which_fix));
    DOES(fms_direct(s, c, "CAV", -1, &said)); /* not in it: the rest of the plan is behind it */
    T_EQ_INT(c->plan->v[c->fms.leg].gap, 0);
    T_EQ_STR(c->plan->v[c->fms.leg].fix.id, "CAV");
    T_ASSERT(said.joins[0] != '\0');
    DOES(fms_then(s, c, NULL, "KUGAN", &said));
    DOES(fms_then(s, c, NULL, "BANOR", &said)); /* that comes later in the plan: it goes on from there */
    T_ASSERT(strstr(legs(c), "CAV KUGAN BANOR PELIX") != NULL);
    DOES(fms_then(s, c, "KUGAN", "X7 CAV", &said));
    T_ASSERT(strstr(legs(c), "KUGAN CAV") != NULL);
    REFUSES(fms_then(s, c, "ROSDI", "BANOR", &said), play_text(TE(sweatbox_fms_not_in_plan), "ROSDI"));
    route_of(s, c, "LUMIX DB501 XDB BANOR PELIX");
    before = c->plan->n;
    DOES(fms_skip(s, c, "XDB", &said));
    T_EQ_INT((long long)(before - c->plan->n), 1);
    T_EQ_STR(legs(c), "LUMIX DB501 BANOR PELIX");
    REFUSES(fms_skip(s, c, "XDB", &said), play_text(TE(sweatbox_fms_not_in_plan), "XDB"));
    REFUSES(fms_skip(s, c, "PELIX", &said), play_text(TE(sweatbox_fms_cannot_skip), "PELIX"));
    /* after a fix a heading, until told */
    DOES(fms_depart(s, c, "DB501", 150, &said));
    T_EQ_INT(c->plan->v[2].d.term == SBX_PT_VM || c->plan->v[2].d.term == SBX_PT_FM, 1);
    /* a heading takes it off its plan, which stays; and back onto it */
    route_of(s, c, "LUMIX DB501 XDB BANOR PELIX");
    OK(c->pub.id, "fh 090");
    T_ASSERT(c->plan != NULL && fms_lnav(c) == LNAV_OFF);
    T_EQ_INT(play_at(s, c->pub.id)->fms_leg, -1);
    REFUSES(fms_offset(s, c, 2, &said), TE(sweatbox_fms_not_along));
    DOES(fms_rejoin(s, c, "BANOR", &said));
    T_EQ_INT(fms_lnav(c), LNAV_ON);
    T_EQ_STR(c->plan->v[c->fms.leg].fix.id, "BANOR");
    OK(c->pub.id, "fh 090");
    DOES(fms_rejoin(s, c, NULL, &said));
    T_EQ_INT(fms_lnav(c), LNAV_ON);
    REFUSES(fms_rejoin(s, c, "ROSDI", &said), play_text(TE(sweatbox_fms_not_in_plan), "ROSDI"));
    /* an orbit, a speed and an altitude leave the plan as it is, too */
    OK(c->pub.id, "orbit l");
    T_ASSERT(c->plan != NULL);
    DOES(fms_rejoin(s, c, NULL, &said));
    T_EQ_INT(c->man, MAN_NONE);
    OK(c->pub.id, "spd 280");
    OK(c->pub.id, "cm 20000");
    T_EQ_INT(fms_lnav(c), LNAV_ON);
    /* arcs */
    REFUSES(fms_arc(s, c, "XDB", 1, 1, -1, &said), TE(sweatbox_fms_arc_miles));
    REFUSES(fms_arc(s, c, "PELIX", 15, 1, -1, &said), play_text(TE(sweatbox_fms_arc_far), "PELIX"));
    REFUSES(fms_join(s, c, "XDB", 400, 0, &said), TE(sweatbox_fms_which_course));
    sbx_sim_free(s);
}

/* Which approach a name means. */
static void names(void)
{
    static const struct {
        const char *said, *id;
    } v[] = {{"I28L", "I28L"},        {"ils28l", "I28L"},     {"ILS 28L", "I28L"},     {"ils rwy 28l", "I28L"}, {"RNAV (GPS) Z RWY 28L", "R28LZ"}, {"ILS or LOC RWY 28L", NULL}, {"28L", "I28L"},
             {"rnav28l", "R28LZ"},    {"rnp z 28L", "R28LZ"}, {"rnav z 28l", "R28LZ"}, {"r28lz", "R28LZ"},      {"ndb28l", "N28L"},
             {"loc34", "L34"},        {"34", "L34"},          {"vor34", "D34"},        {"vor/dme 34", "D34"},   {"d34", "D34"},
             {"16", "I16"},           {"rnp16", "H16"},       {"ils 10r", "I10R"},     {"gls28l", NULL},        {"ils 09", NULL},
             {"", NULL},              {"ils", NULL},          {"rnav y 28l", NULL}};
    sbx_sim *s = fly_world();
    ac *c = flying(s);
    size_t i;
    for (i = 0; i < sizeof v / sizeof v[0]; i++) {
        const char *id = fapp_find(s, "XXDB", v[i].said);
        t_checks++;
        if ((id == NULL) != (v[i].id == NULL) || (id != NULL && strcmp(id, v[i].id) != 0))
            t_fail(__FILE__, __LINE__, "\"%s\" is %s, want %s", v[i].said, id != NULL ? id : "none", v[i].id != NULL ? v[i].id : "none");
    }
    REFUSES(fms_approach(s, c, "ils 09", NULL, 1, &said), play_text(TE(sweatbox_fms_no_approach), "XXDB", "ils 09"));
    REFUSES(fms_approach(s, c, "", NULL, 1, &said), TE(sweatbox_fms_which_approach));
    REFUSES(fms_approach(s, c, "ils28l", "PELIX", 1, &said), play_text(TE(sweatbox_fms_no_transition), "I28L", "PELIX"));
    REFUSES(fms_clear_approach(s, c, &said), TE(sweatbox_fms_no_plan));
    sbx_sim_free(s);
}

static void procedures(void)
{
    sbx_sim *s = fly_world();
    ac *c = flying(s);
    size_t i, n;
    /* an arrival into the approach: one way, no fix twice, the transition from where the arrival ends */
    route_of(s, c, "LUMIX.LUMI2R/28L XXDB");
    REFUSES(fms_clear_approach(s, c, &said), TE(sweatbox_fms_none_expected));
    DOES(fms_approach(s, c, "ils28l", NULL, 0, &said));
    T_EQ_STR(legs(c), "LUMIX DB501 DB502 DB503 GERPA CI28L FF28L 28L (1000) ROMAG ROMAG");
    T_EQ_STR(c->plan->app_trans, "GERPA");
    T_EQ_INT(c->fms.cleared, 0);
    for (i = 0; i < c->plan->n; i++)
        T_ASSERT(!c->plan->v[i].gap);
    T_EQ_INT((long long)c->plan->map, 7);
    T_EQ_INT((long long)c->plan->faf, 6);
    T_EQ_INT((long long)c->plan->missed_at, 8);
    DOES(fms_clear_approach(s, c, &said));
    T_EQ_INT(c->fms.cleared, 1);
    DOES(fms_cancel_approach(s, c, &said));
    T_EQ_INT(c->fms.cleared, 0);
    REFUSES(fms_cancel_approach(s, c, &said), TE(sweatbox_fms_not_cleared));
    /* the other runway: the arrival and the approach follow */
    DOES(fms_clear_approach(s, c, &said));
    DOES(fms_runway(s, c, "28R", &said));
    T_EQ_STR(c->plan->app, "I28R");
    T_EQ_STR(c->plan->rwy_arr, "28R");
    T_EQ_INT(c->fms.cleared, 1);
    DOES(fms_runway(s, c, "10l", &said));
    T_EQ_STR(c->plan->app, "I10L");
    T_ASSERT(strstr(legs(c), "DB502 DORUN CI10L FF10L 10L") != NULL);
    DOES(fms_runway(s, c, "16", &said)); /* the arrival is not for it */
    T_ASSERT(play_like(said.note, play_text(TE(sweatbox_fms_star_ends_early), "LUMI2R", "16")));
    REFUSES(fms_runway(s, c, "09", &said), play_text(TE(sweatbox_fms_no_runway), "XXDB", "09"));
    /* by a transition, by a fix on the way, by vectors, and with the turn back at the beginning */
    DOES(fms_approach(s, c, "ils28l", "nolda", 1, &said));
    T_EQ_STR(c->plan->app_trans, "NOLDA");
    DOES(fms_approach(s, c, "ils28l", "FF28L", 1, &said));
    T_EQ_STR(c->plan->v[c->fms.leg].fix.id, "FF28L");
    DOES(fms_approach(s, c, "ils28l", "XDB", 1, &said));
    n = c->plan->n;
    DOES(fms_straight_in(s, c, &said));
    T_EQ_INT((long long)(n - c->plan->n), 1);
    for (i = 0; i < c->plan->missed_at; i++)
        T_ASSERT(!fleg_is_hold(&c->plan->v[i]));
    REFUSES(fms_circle(s, c, "09", &said), play_text(TE(sweatbox_fms_no_runway), "XXDB", "09"));
    DOES(fms_circle(s, c, "10R", &said));
    REFUSES(fms_sidestep(s, c, "16", &said), play_text(TE(sweatbox_fms_not_beside), "16", "28L", "16"));
    DOES(fms_sidestep(s, c, "28R", &said));
    /* a departure in the air makes no sense, another arrival does */
    REFUSES(fms_star(s, c, "NIX1A", NULL, NULL, &said), play_text(TE(sweatbox_fms_no_star), "XXDB", "NIX1A"));
    REFUSES(fms_star(s, c, "ROSD1N", NULL, "28R", &said), play_text(TE(sweatbox_fms_not_for_runway), "ROSD1N", "28R"));
    DOES(fms_star(s, c, "ROSD1N", NULL, "28L", &said));
    T_EQ_STR(c->plan->star, "ROSD1N");
    REFUSES(fms_star(s, c, "LUMI2R", "BANOR", "28L", &said), play_text(TE(sweatbox_fms_no_transition), "LUMI2R", "BANOR"));
    DOES(fms_star(s, c, "TEVKA.LUMI2R", NULL, "28L", &said));
    T_EQ_STR(c->plan->star_trans, "TEVKA");
    REFUSES(fms_missed(s, c, &said), TE(sweatbox_fms_no_missed));
    sbx_sim_free(s);
}

/* Altitudes, speeds and holds: what is refused, and what is noted. */
static void limits(void)
{
    sbx_sim *s = fly_world();
    ac *c = flying(s);
    fms_holding h;
    REFUSES(fms_via(s, c, 0, -1, &said), TE(sweatbox_fms_no_plan));
    route_of(s, c, "LUMIX XDB BANOR");
    REFUSES(fms_via(s, c, 0, -1, &said), TE(sweatbox_fms_no_descend_via));
    REFUSES(fms_via(s, c, 1, -1, &said), TE(sweatbox_fms_no_climb_via));
    route_of(s, c, "LUMIX.LUMI2R/28L XXDB");
    DOES(fms_via(s, c, 0, -1, &said));
    T_EQ_INT((int)c->hold_alt, 4000);
    REFUSES(fms_via(s, c, 0, 30000, &said), play_text(TE(sweatbox_fms_below_already), 30000));
    REFUSES(fms_via(s, c, 1, 10000, &said), play_text(TE(sweatbox_fms_above_already), 10000));
    DOES(fms_cross(s, c, "DB501", 0, SBX_ALT_AT, 11000, SBX_SPD_MOST, 250, &said));
    T_ASSERT(c->plan->v[1].d.alt == SBX_ALT_AT && c->plan->v[1].d.alt1 == 11000 && c->plan->v[1].told_alt && c->plan->v[1].told_spd);
    DOES(fms_cross(s, c, "DB501", 10, SBX_ALT_AT, 15000, SBX_SPD_NONE, 0, &said));
    T_ASSERT(c->plan->v[1].fix.kind != 0 && fabs(sbx_dist_nm(c->plan->v[1].fix.pos, fly_pt(s, "DB501").pos) - 10.0) < 0.1);
    REFUSES(fms_cross(s, c, "ROSDI", 0, SBX_ALT_AT, 11000, SBX_SPD_NONE, 0, &said), play_text(TE(sweatbox_fms_not_in_plan), "ROSDI"));
    REFUSES(fms_cross(s, c, "DB501", 500, SBX_ALT_AT, 11000, SBX_SPD_NONE, 0, &said), play_text(TE(sweatbox_fms_not_so_far), 500.0, "DB501"));
    REFUSES(fms_altitude_by(s, c, 11000, NULL, 0, &said), TE(sweatbox_fms_how_far));
    DOES(fms_altitude_by(s, c, 5000, NULL, 10, &said));
    T_ASSERT(play_like(said.note, TE(sweatbox_fms_not_in_time)));
    REFUSES(fms_discretion(s, c, 30000, &said), play_text(TE(sweatbox_fms_only_down), 30000));
    DOES(fms_no_altitudes(s, c, NULL, &said));
    DOES(fms_no_speeds(s, c, NULL, &said));
    REFUSES(fms_no_altitudes(s, c, "DB502", &said), play_text(TE(sweatbox_fms_no_limit), "DB502"));
    REFUSES(fms_mach(s, c, 1.7, &said), TE(sweatbox_fms_mach_range));
    DOES(fms_mach(s, c, 0.78, &said));
    DOES(fms_speed(s, c, FSPD_EXACT, 900, NULL, 0, &said));
    T_ASSERT(play_like(said.note, TE(sweatbox_fms_speed_can)));
    REFUSES(fms_leave_hold(s, c, &said), TE(sweatbox_fms_no_hold));
    REFUSES(fms_hold_until(s, c, 900000, &said), TE(sweatbox_fms_no_hold));
    /* a hold as published there, and one as told */
    route_of(s, c, "LUMIX KUGAN BANOR");
    DOES(fms_hold(s, c, "KUGAN", NULL, &said));
    T_EQ_INT(c->plan->v[2].d.term, SBX_PT_HM);
    T_ASSERT(fabs((double)c->plan->v[2].crs_true - 182.0) < 0.01 && c->plan->v[2].d.turn == 'R');
    DOES(fms_leave_hold(s, c, &said)); /* before it is there: not at all */
    T_EQ_STR(legs(c), "LUMIX KUGAN BANOR");
    memset(&h, 0, sizeof h);
    h.inbound = 270;
    h.turn = -1;
    h.nm = 7;
    DOES(fms_hold(s, c, "KUGAN", &h, &said));
    T_ASSERT(c->plan->v[2].d.turn == 'L' && fabs((double)c->plan->v[2].crs_true - 267.0) < 0.01 && fabs((double)c->plan->v[2].d.dist - 7.0) < 0.01);
    DOES(fms_hold_until(s, c, 900000, &said));
    DOES(fms_hold(s, c, NULL, NULL, &said)); /* here */
    c = fly_ac(s, "C172", sbx_offset(over_the_field(), 90, 20), 3000, 90, 100);
    REFUSES(fms_mach(s, c, 0.5, &said), TE(sweatbox_fms_mach_jets));
    c->pub.on_ground = 1;
    REFUSES(fms_direct(s, c, "XDB", -1, &said), TE(sweatbox_fms_on_ground));
    sbx_sim_free(s);
}

/* The lists of procedures, and one of them leg by leg. */
static char lines[60][200];
static size_t nlines;
static void keep_line(void *ud, const char *line)
{
    (void)ud;
    if (nlines < 60)
        snprintf(lines[nlines++], sizeof lines[0], "%s", line);
}

static void lists(void)
{
    sbx_sim *s = fly_world();
    size_t all, i;
    int seen = 0;
    memset(&said, 0, sizeof said);
    nlines = 0;
    all = fms_procedures(s, NULL, 0, NULL, keep_line, NULL);
    T_EQ_INT((long long)all, (long long)nlines);
    T_EQ_INT((long long)all, 8 + 3 + 10);
    nlines = 0;
    fms_procedures(s, "xxdb", SBX_NP_SID, "28L", keep_line, NULL);
    for (i = 0; i < nlines; i++)
        seen += strstr(lines[i], "LUMI1A") != NULL || strstr(lines[i], "NIDE1F") != NULL || strstr(lines[i], "VELB1V") != NULL ||
                strstr(lines[i], "TOPA2T") != NULL;
    T_EQ_INT((long long)nlines, 4);
    T_EQ_INT(seen, 4);
    T_EQ_INT((long long)fms_procedures(s, "QQQQ", 0, NULL, keep_line, NULL), 0);
    nlines = 0;
    T_EQ_INT(fms_chart(s, NULL, "ils28l", NULL, keep_line, NULL, &said), 0);
    T_ASSERT(nlines > 6);
    T_EQ_INT(fms_chart(s, NULL, "NIX", NULL, keep_line, NULL, &said), -1);
    T_ASSERT(play_like(said.err, play_text(TE(sweatbox_fms_no_procedure), "XXDB", "NIX")));
    sbx_sim_free(s);
}

void suite_sbx_fms(void)
{
    as_before();
    routes();
    changes();
    names();
    procedures();
    limits();
    lists();
}
