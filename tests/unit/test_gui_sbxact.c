/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the sweatbox's window offers to say to an aircraft (gui/sbxact.h), with
 * records made by hand. That the simulation takes all of it is tested where the
 * simulation is: tests/gui/sbxui_panel.c. The airport is that of nav_world.h. */
#include <string.h>

#include "gui/sbxact.h"
#include "nav_world.h"
#include "sweatbox/cmd.h"
#include "sweatbox/fmstype.h"
#include "sweatbox/sim.h"
#include "text/gui.h"
#include "harness.h"
#include "suites.h"

typedef struct {
    v2_sbx_aircraft a;
    v2_sbx_fms f;
    v2_sbx_route r;
    sca_seen s;
} scene;

static sbx_apt apt;
static const sbx_nav *nav;
static scene w; /* the records are big */

static void at(double lat, double lon)
{
    w.a.lat_e7 = (int32_t)(lat * 1e7);
    w.a.lon_e7 = (int32_t)(lon * 1e7);
}

/* An airliner by IFR in the air or on the ground of the airport, with nothing told. */
static void one(int st)
{
    memset(&w, 0, sizeof w);
    w.a.session = 7;
    memcpy(w.a.callsign, "EIN12A", 7);
    memcpy(w.a.type, "A320", 5);
    w.a.engine = 'J';
    w.a.weight = 'L';
    w.a.rules = 'I';
    w.a.st = (uint8_t)st;
    w.a.alt_ft = 240;
    w.a.on_ground = st < SBX_ST_DEPARTING || (st >= SBX_ST_LANDING && st < SBX_ST_COUNT);
    if (!w.a.on_ground)
        w.a.alt_ft = 4000;
    w.a.want_hdg = w.a.want_alt = w.a.want_kt = -1;
    w.a.fms_leg = -1;
    at(NAV_WORLD_LAT, NAV_WORLD_LON);
    w.s.a = &w.a;
    w.s.apt = &apt;
    w.s.runway = "";
    w.s.others = 1;
    w.s.told = "";
}

/* The nose so many degrees right of the course of its runway. */
static void nose(int off)
{
    sbx_runway r;
    T_ASSERT(sbx_apt_runway(&apt, w.a.runway, &r) == 0);
    w.a.hdg = (uint32_t)((int)(r.course + apt.magvar + 720.0 + off) % 360);
}

/* So many miles out on the final of that runway. */
static void out_on(const char *runway, double nm)
{
    sbx_runway r;
    sbx_pt p;
    T_ASSERT(sbx_apt_runway(&apt, runway, &r) == 0);
    p = sbx_offset(r.threshold, r.course + 180.0, nm);
    at(p.lat, p.lon);
}

/* On its way to that runway, 2000 ft of it to go, and what there is to hold short of before. */
static void taxies(const char *runway, const char *before)
{
    v2_sbx_route *r = &w.r;
    memcpy(w.a.runway, runway, strlen(runway) + 1u);
    w.a.way = r->way = 5;
    r->npoint = 3;
    r->point[0].lat_e7 = (int32_t)(NAV_WORLD_LAT * 1e7);
    r->point[0].lon_e7 = r->point[1].lon_e7 = r->point[2].lon_e7 = (int32_t)(NAV_WORLD_LON * 1e7);
    r->point[1].lat_e7 = r->point[0].lat_e7 + 27000; /* 1000 ft */
    r->point[2].lat_e7 = r->point[0].lat_e7 + 54000;
    r->nhold = before[0] != '\0' ? 2 : 1;
    r->hold[0].at = 1;
    memcpy(r->hold[0].name, before, strlen(before) + 1u);
    r->hold[r->nhold - 1u].at = 2;
    memcpy(r->hold[r->nhold - 1u].name, runway, strlen(runway) + 1u);
    w.a.way_held = (1u << r->nhold) - 1u;
    w.s.r = r;
}

static void vfr(int helo)
{
    memcpy(w.a.type, helo ? "R44" : "C172", helo ? 4 : 5);
    w.a.rules = 'V';
    w.a.weight = 'S';
    w.a.engine = helo ? 'H' : 'P';
    w.a.helo = (uint8_t)helo;
}

static void leg(const char *name, int sec, unsigned flags, double lat, double lon)
{
    v2_sbx_leg *l = &w.f.leg[w.f.nleg++];
    memcpy(l->name, name, strlen(name) + 1u);
    l->sec = (uint8_t)sec;
    l->flags = flags;
    l->crs = -1;
    l->pos.lat_e7 = (int32_t)(lat * 1e7);
    l->pos.lon_e7 = (int32_t)(lon * 1e7);
}

/* On its arrival to 28L, 20 miles out in the east. */
static void arrival(void)
{
    one(SBX_ST_FLYING);
    w.s.data = 1;
    w.a.fms = w.f.fms = 3;
    w.a.lnav = LNAV_ON;
    w.a.fms_leg = 1;
    memcpy(w.f.arr, "XXDB", 5);
    memcpy(w.a.arr, "XXDB", 5);
    memcpy(w.f.rwy_arr, "28L", 4);
    memcpy(w.f.star, "LUMI2R", 7);
    memcpy(w.f.app, "I28L", 5);
    memcpy(w.a.approach, "I28L", 5);
    memcpy(w.a.next, "DB501", 6);
    at(NAV_WORLD_LAT, NAV_WORLD_LON + 0.55);
    leg("LUMIX", 2, V2_SBX_L_DONE, NAV_WORLD_LAT, NAV_WORLD_LON + 0.8);
    leg("DB501", 2, V2_SBX_L_ACTIVE, NAV_WORLD_LAT, NAV_WORLD_LON + 0.45);
    leg("NOLDA", 3, 0, NAV_WORLD_LAT - 0.01, NAV_WORLD_LON + 0.3);
    leg("28L", 3, V2_SBX_L_MAP, NAV_WORLD_LAT - 0.01, NAV_WORLD_LON + 0.02);
    w.f.leg[1].alt = SBX_ALT_BELOW; /* its arrival leads it down */
    w.f.leg[1].alt1 = 3000;
    w.f.leg[1].spd = SBX_SPD_MOST;
    w.f.leg[1].kt = 230;
    w.s.f = &w.f;
    w.s.nav = nav;
}

static sca_action v[SCA_ALL];

/* The place of a line among the buttons, from 1; 0 it is not there. */
static size_t button(const char *line)
{
    size_t i, n = sca_actions(&w.s, v);
    for (i = 0; i < n; i++)
        if (strcmp(v[i].line, line) == 0)
            return i + 1u;
    return 0;
}

static int in_menu(const char *line)
{
    size_t i, n = sca_all(&w.s, v, SCA_ALL);
    for (i = 0; i < n; i++)
        if (strcmp(v[i].line, line) == 0)
            return 1;
    return 0;
}

static const char *label_of(const char *line)
{
    size_t i = button(line);
    return i > 0 ? v[i - 1u].label : "";
}

/* A text with its one value: at "%s", and in a translation at "%1$s". */
static const char *with(const char *text, const char *z)
{
    static char out[96];
    const char *p = strchr(text, '%'), *end = p != NULL ? strchr(p, 's') : NULL;
    size_t n = p != NULL ? (size_t)(p - text) : 0, l = strlen(z);
    T_ASSERT(end != NULL && strlen(text) + l < sizeof out);
    if (end == NULL || strlen(text) + l >= sizeof out)
        return "";
    memcpy(out, text, n);
    memcpy(out + n, z, l);
    memcpy(out + n + l, end + 1, strlen(end + 1) + 1u);
    return out;
}

/* ---- the ground ------------------------------------------------------------------------ */

static void test_ground(void)
{
    sca_action x;
    one(SBX_ST_PARKED);
    T_EQ_INT(sca_state(&w.s), SCA_PARKED);
    T_EQ_INT(button("push "), 1);
    T_EQ_INT(v[0].kind, SCT_FIRST);
    T_ASSERT(button("taxi ") == 2);
    vfr(0); /* a small one taxies off */
    T_EQ_INT(button("taxi "), 1);
    vfr(1);
    T_ASSERT(strncmp(v[0].line, "taxi", 4) == 0 && button("push ") == 0);
    T_EQ_INT(sca_cells(&w.s), 0);
    T_EQ_INT(sca_go_around(&w.s, &x), 0);

    one(SBX_ST_HOLD_SHORT); /* short of the runway that it takes off from */
    memcpy(w.a.runway, "28R", 4);
    memcpy(w.a.hold_short, "28R", 4);
    T_EQ_INT(sca_state(&w.s), SCA_READY);
    T_EQ_INT(button("cto"), 1);
    T_EQ_STR(label_of("cto"), with(T(gui_sweatbox_action_take_off), "28R"));
    T_ASSERT(button("pos") == 2 && button("cross 28r") == 0);
    T_ASSERT(button("ctomlt") == 0 && in_menu("ctomlt")); /* nobody says that to an airliner by IFR */
    T_EQ_INT(sca_cells(&w.s), SCA_HDG);
    vfr(0);
    T_ASSERT(button("cto") == 1 && button("ctomlt") > 0 && button("ctomrt") > 0);
    w.a.cleared_takeoff = 1;
    T_EQ_INT(sca_state(&w.s), SCA_TAKES_OFF);
    T_ASSERT(button("cto") == 0 && button("ctoc") > 0);

    one(SBX_ST_HOLD_SHORT); /* short of another one */
    memcpy(w.a.runway, "28R", 4);
    memcpy(w.a.hold_short, "16", 3);
    T_EQ_INT(sca_state(&w.s), SCA_CROSSES);
    T_EQ_INT(button("cross 16"), 1);
    T_EQ_STR(label_of("cross 16"), with(T(gui_sweatbox_action_cross_runway), "16"));
    T_ASSERT(button("cto") == 0 && button("pos") == 0 && !in_menu("cto"));

    one(SBX_ST_HOLD_SHORT); /* it has landed on 16, and its way to the stand leads back across that: no take-off */
    taxies("16", "16");
    w.r.hold[1].name[0] = '\0'; /* there it is clear of it */
    memcpy(w.a.hold_short, "16", 3);
    T_EQ_INT(sca_state(&w.s), SCA_CROSSES);
    T_EQ_INT(button("cross 16"), 1);
    T_ASSERT(button("cto") == 0 && button("pos") == 0 && !in_menu("cto") && !in_menu("ctomlt"));

    one(SBX_ST_TAXI); /* on its way: a runway to cross, and then the one that it takes off from */
    taxies("28R", "16");
    T_EQ_INT(sca_state(&w.s), SCA_TAXIES);
    T_ASSERT(button("hold") > 0 && button("cross 16") > 0 && button("pos") == 0 && button("cto") == 0);
    T_ASSERT(v[0].kind == SCT_PLAIN); /* nothing has to be said */
    w.a.way_held = 2; /* it is across */
    T_ASSERT(button("cross 16") == 0 && button("pos") > 0 && button("cto") > 0);
    w.r.back = 1; /* it is pushed back that far, 1000 ft: the points are counted, not feet */
    w.a.way_ft = 900;
    T_EQ_INT(sca_state(&w.s), SCA_PUSHED);
    T_ASSERT(button("pos") == 0 && button("cto") == 0 && button("taxi ") == 1);
    w.a.way_ft = 1100;
    T_EQ_INT(sca_state(&w.s), SCA_TAXIES);
    w.r.back = 0;
    w.s.told = "taxi a; hold"; /* the last of what was said in one breath */
    w.s.told_s = 3.0;
    T_EQ_INT(sca_state(&w.s), SCA_HELD);
    T_EQ_INT(button("res"), 1);

    one(SBX_ST_CLEAR);
    T_EQ_INT(button("taxi "), 1);
    T_EQ_STR(v[0].label, T(gui_sweatbox_action_taxi_to_stand));
    T_ASSERT(button("hold") == 0);
}

/* ---- the pattern --------------------------------------------------------------------------- */

static void test_pattern(void)
{
    sca_action l[4], x;
    int part, side;
    one(SBX_ST_DOWNWIND);
    vfr(0);
    memcpy(w.a.runway, "28R", 4);
    w.a.traffic = 1;
    w.a.landing = SBX_LAND_TOUCH_GO;
    nose(180);
    T_EQ_INT(sca_state(&w.s), SCA_DOWNWIND);
    T_ASSERT(button("mr3") == 0 && button("ml3") > 0); /* away from the runway: it flies to the right */
    w.a.traffic = -1;
    T_ASSERT(button("mr3") > 0 && button("ml3") == 0);
    T_EQ_INT(sca_landings(&w.s, l), 4);
    T_ASSERT(l[1].kind == SCT_ON && l[0].kind == SCT_PLAIN && l[2].kind == SCT_PLAIN && l[3].kind == SCT_PLAIN);
    T_EQ_INT(sca_go_around(&w.s, &x), 0); /* it is not on final */
    nose(130); /* it turns: not now */
    T_ASSERT(button("mr3") == 0 && button("ml3") == 0);
    w.a.st = SBX_ST_FINAL;
    nose(0);
    at(NAV_WORLD_LAT, NAV_WORLD_LON + 0.08);
    w.a.alt_ft = 1100;
    T_EQ_INT(sca_state(&w.s), SCA_V_FINAL);
    T_ASSERT(sca_go_around(&w.s, &x) && strcmp(x.line, "ga") == 0);
    T_EQ_INT(button("taxi "), 0); /* only with a full stop there is something to taxi */
    w.a.landing = SBX_LAND_FULL_STOP;
    T_ASSERT(button("taxi ") > 0);

    one(SBX_ST_FLYING); /* and into it */
    vfr(0);
    w.s.runway = "28R";
    T_EQ_INT(sca_state(&w.s), SCA_V_FLIES);
    part = sca_joins(&w.s, &side);
    T_ASSERT(part >= 0 && part < SCA_PARTS && (side == -1 || side == 1));
    T_ASSERT(sca_join(&w.s, "28R", -1, SCA_DOWNWIND_LEG, &x) && strcmp(x.line, "eld 28r") == 0);
    T_ASSERT(sca_join(&w.s, "10L", 1, SCA_BASE_LEG, &x) && strcmp(x.line, "erb 10l") == 0);
    T_ASSERT(sca_join(&w.s, "10L", 1, SCA_STRAIGHT_IN, &x) && strcmp(x.line, "ef 10l") == 0);
    T_EQ_INT(sca_join(&w.s, "05", 1, SCA_BASE_LEG, &x), 0); /* there is no such runway */
    T_EQ_INT(sca_join(&w.s, "28R", 1, SCA_PARTS, &x), 0);
    T_ASSERT((button("eld 28r") | button("erd 28r") | button("ef 28r")) == 1);
    one(SBX_ST_PARKED);
    T_EQ_INT(sca_join(&w.s, "28R", -1, SCA_DOWNWIND_LEG, &x), 0);
}

/* The rows of choices about its circuit: every one has what holds, lit, and what would change it. */
static int lit(int row, const char *line, size_t want)
{
    static sca_action c[SCA_CHOICES];
    size_t n = sca_circuit(&w.s, row, c), i, on = 0, is = n;
    T_EQ_INT((int)n, (int)want);
    for (i = 0; i < n; i++) {
        T_ASSERT(c[i].kind == SCT_ON || c[i].kind == SCT_PLAIN);
        T_ASSERT(c[i].label[0] != '\0' && c[i].line[0] != '\0');
        if (c[i].kind == SCT_ON) {
            on++;
            is = i;
        }
    }
    return on == 1 && strcmp(c[is].line, line) == 0;
}

static int chooses(int row, const char *line)
{
    static sca_action c[SCA_CHOICES];
    size_t n = sca_circuit(&w.s, row, c), i;
    for (i = 0; i < n; i++)
        if (strcmp(c[i].line, line) == 0)
            return 1;
    return 0;
}

static void test_circuit(void)
{
    static sca_action c[SCA_CHOICES];
    int row;
    one(SBX_ST_DOWNWIND);
    vfr(0);
    memcpy(w.a.runway, "28R", 4);
    w.a.traffic = 1;
    w.a.alt_ft = NAV_WORLD_ELEV + 1000;
    nose(180);
    for (row = 0; row < SCA_ROWS; row++)
        T_EQ_INT((int)sca_circuit(&w.s, row, c), 0); /* an older server does not say what holds: buttons instead */
    T_ASSERT(button("msa") > 0);
    w.a.circuit_nm10 = 10;
    T_EQ_INT((int)button("msa"), 0);
    T_ASSERT(lit(SCA_ROW_RUNWAY, "rwy 28r", 6) && lit(SCA_ROW_SIDE, "rwy 28r right", 2));
    T_ASSERT(lit(SCA_ROW_APPROACH, "mna", 2) && lit(SCA_ROW_SIZE, "ps 1", 5));
    T_ASSERT(chooses(SCA_ROW_RUNWAY, "rwy 10l") && chooses(SCA_ROW_RUNWAY, "rwy 16") && chooses(SCA_ROW_SIDE, "rwy 28r left"));
    T_ASSERT(chooses(SCA_ROW_APPROACH, "msa") && chooses(SCA_ROW_SIZE, "ps 0.5") && chooses(SCA_ROW_SIZE, "ps 3"));
    w.a.circuit = V2_SBX_CIRCUIT_SHORT;
    w.a.circuit_nm10 = 15;
    w.a.traffic = -1;
    T_ASSERT(lit(SCA_ROW_APPROACH, "msa", 2) && lit(SCA_ROW_SIZE, "ps 1.5", 5) && lit(SCA_ROW_SIDE, "rwy 28r left", 2));
    w.a.circuit_nm10 = 12; /* told by hand: none of these */
    T_ASSERT(!lit(SCA_ROW_SIZE, "ps 1", 5));
    /* low on final there is only the way over to the one beside it */
    w.a.circuit_nm10 = 10;
    w.a.st = SBX_ST_FINAL;
    nose(0);
    out_on("28R", 1.0);
    w.a.alt_ft = NAV_WORLD_ELEV + 300;
    T_ASSERT(lit(SCA_ROW_RUNWAY, "rwy 28r", 2) && chooses(SCA_ROW_RUNWAY, "rwy 28l"));
    T_EQ_INT((int)sca_circuit(&w.s, SCA_ROW_APPROACH, c), 0); /* it is on final already */
    w.a.alt_ft = NAV_WORLD_ELEV + 900;
    T_ASSERT(lit(SCA_ROW_RUNWAY, "rwy 28r", 6));
    /* not in one: on a stand, and on its way through */
    one(SBX_ST_PARKED);
    for (row = 0; row < SCA_ROWS; row++)
        T_EQ_INT((int)sca_circuit(&w.s, row, c), 0);
    one(SBX_ST_FLYING);
    for (row = 0; row < SCA_ROWS; row++)
        T_EQ_INT((int)sca_circuit(&w.s, row, c), 0);
}

/* ---- landing behind another one ------------------------------------------------------------- */

static v2_sbx_aircraft crowd[3]; /* the first one is the aircraft itself */

/* Aircraft i in the circuit to that runway: so many miles before its threshold, and so many to the right of the final. */
static void put_ac(size_t i, const char *callsign, const char *runway, int st, double out, double right)
{
    v2_sbx_aircraft *o = &crowd[i];
    sbx_runway r;
    sbx_pt p;
    T_ASSERT(sbx_apt_runway(&apt, runway, &r) == 0);
    memset(o, 0, sizeof *o);
    p = sbx_offset(sbx_offset(r.threshold, r.course + (out < 0.0 ? 0.0 : 180.0), out < 0.0 ? -out : out), r.course + (right < 0.0 ? 270.0 : 90.0), right < 0.0 ? -right : right);
    o->session = 7u + (uint32_t)i;
    memcpy(o->callsign, callsign, strlen(callsign) + 1u);
    memcpy(o->type, "C172", 5);
    o->engine = 'P';
    o->weight = 'S';
    o->rules = 'V';
    o->st = (uint8_t)st;
    o->alt_ft = 1200;
    o->fms_leg = -1;
    o->want_hdg = o->want_alt = o->want_kt = -1;
    memcpy(o->runway, runway, strlen(runway) + 1u);
    o->traffic = 1;
    o->lat_e7 = (int32_t)(p.lat * 1e7);
    o->lon_e7 = (int32_t)(p.lon * 1e7);
    o->hdg = (uint32_t)((int)(r.course + apt.magvar + 720.0 + (st == SBX_ST_DOWNWIND ? 180.0 : st == SBX_ST_BASE ? 270.0 : 0.0)) % 360);
}

/* May it be told to follow the others, 1 the first, 2 the second? All ways to ask say the same. */
static unsigned whom(size_t n)
{
    unsigned got = 0;
    size_t i;
    char line[32];
    w.a = crowd[0];
    w.s.ac = crowd;
    w.s.nac = n;
    w.s.others = n > 1u;
    for (i = 1; i < n; i++) {
        int may = sca_may_land_behind(&w.s, &crowd[i]);
        snprintf(line, sizeof line, "follow %s", crowd[i].callsign);
        T_EQ_INT(sca_can(&w.s, line), may);
        got |= may ? 1u << (i - 1u) : 0u;
    }
    T_EQ_INT(sca_can(&w.s, "follow "), got != 0);
    T_EQ_INT(sca_may_land_behind(&w.s, &crowd[0]), 0); /* itself */
    T_EQ_INT(sca_can(&w.s, "follow ZZ99"), 0);
    return got;
}

static void test_land_behind(void)
{
    one(SBX_ST_DOWNWIND);
    put_ac(0, "EIN12A", "28L", SBX_ST_DOWNWIND, -0.2, 1.0);
    T_EQ_INT(whom(1), 0); /* nobody else is there */
    T_ASSERT(button("follow ") == 0);
    put_ac(1, "EIN1", "28L", SBX_ST_FINAL, 6.0, 0.0);
    T_EQ_INT(whom(2), 1);
    T_ASSERT(button("follow ") > 0 && in_menu("follow "));
    put_ac(2, "EIN2", "28L", SBX_ST_DOWNWIND, 0.5, 1.0); /* ahead of it on the same leg */
    T_EQ_INT(whom(3), 3);
    put_ac(2, "EIN2", "28L", SBX_ST_DOWNWIND, -1.0, 1.0); /* behind it */
    T_EQ_INT(whom(3), 1);
    memcpy(crowd[2].behind, "EIN1", 5); /* and that one lands behind the first already */
    T_EQ_INT(whom(3), 0);
    put_ac(2, "EIN2", "28L", SBX_ST_BASE, 1.0, 0.6);
    T_EQ_INT(whom(3), 3);
    memcpy(crowd[2].behind, "EIN12A", 7); /* one that is to land behind this one */
    T_EQ_INT(whom(3), 1);

    put_ac(1, "EIN1", "28R", SBX_ST_FINAL, 6.0, 0.0); /* another runway beside it, one that crosses, the other end of its own */
    T_EQ_INT(whom(2), 0);
    put_ac(1, "EIN1", "34", SBX_ST_FINAL, 4.0, 0.0);
    T_EQ_INT(whom(2), 1);
    put_ac(1, "EIN1", "10R", SBX_ST_FINAL, 4.0, 0.0);
    T_EQ_INT(whom(2), 0);
    put_ac(1, "EIN1", "28L", SBX_ST_FINAL, 18.0, 0.0); /* too far out, over the runway, on it, and one that only flies */
    T_EQ_INT(whom(2), 0);
    put_ac(1, "EIN1", "28L", SBX_ST_FINAL, -0.1, 0.0);
    T_EQ_INT(whom(2), 0);
    put_ac(1, "EIN1", "28L", SBX_ST_LANDING, -0.2, 0.0);
    crowd[1].on_ground = 1;
    T_EQ_INT(whom(2), 0);
    put_ac(1, "EIN1", "28L", SBX_ST_FLYING, 6.0, 0.0);
    T_EQ_INT(whom(2), 0);
    crowd[1].app_cleared = 1; /* along an approach */
    crowd[1].lnav = LNAV_ON;
    memcpy(crowd[1].approach, "I28L", 5);
    T_EQ_INT(whom(2), 1);
    memcpy(crowd[1].approach, "I28R", 5);
    T_EQ_INT(whom(2), 0);
    memcpy(crowd[1].approach, "I28L", 5);
    crowd[1].missed = 1;
    T_EQ_INT(whom(2), 0);

    put_ac(0, "EIN12A", "28L", SBX_ST_FINAL, 6.0, 0.0); /* on final: only with the room there already */
    put_ac(1, "EIN1", "28L", SBX_ST_FINAL, 3.0, 0.0);
    T_EQ_INT(whom(2), 1);
    put_ac(1, "EIN1", "28L", SBX_ST_FINAL, 5.7, 0.0);
    T_EQ_INT(whom(2), 0);
    put_ac(1, "EIN1", "28L", SBX_ST_FINAL, 8.0, 0.0);
    T_EQ_INT(whom(2), 0);
    put_ac(1, "EIN1", "28L", SBX_ST_DOWNWIND, 0.5, 1.0);
    T_EQ_INT(whom(2), 0);
    put_ac(1, "EIN1", "28L", SBX_ST_FINAL, 3.0, 0.0);
    crowd[0].st = SBX_ST_FLYING; /* it is not in the circuit, and was not told to enter it */
    T_EQ_INT(whom(2), 0);
    w.s.told = "erd 28l";
    T_EQ_INT(whom(2), 1);
    w.s.told = "fh 250";
    T_EQ_INT(whom(2), 0);
    put_ac(0, "EIN12A", "28L", SBX_ST_PARKED, 0.0, 0.5); /* and on the ground it is about the taxiways */
    crowd[0].on_ground = 1;
    w.s.told = "";
    T_EQ_INT(whom(2), 0);
}

/* ---- by a flight plan ----------------------------------------------------------------------- */

static int label_is(const char *label)
{
    size_t i, n = sca_actions(&w.s, v);
    for (i = 0; i < n; i++)
        if (strcmp(v[i].label, label) == 0)
            return 1;
    return 0;
}

static void test_plan(void)
{
    sca_action x;
    char back[24];
    arrival();
    T_EQ_INT(sca_state(&w.s), SCA_ARRIVES);
    T_ASSERT(button("dct ") > 0 && button("dvia") > 0 && button("app i28l") > 0 && button("hfix db501") > 0);
    T_EQ_INT(button("rejoin"), 0); /* it is on it */
    w.a.vnav = VNAV_VIA;
    T_EQ_INT(button("dvia"), 0);
    w.a.vnav = VNAV_OFF;

    w.a.lnav = LNAV_OFF; /* a heading: the approach is what comes next */
    w.a.fms_leg = -1;
    w.a.want_hdg = 250;
    T_EQ_INT(sca_state(&w.s), SCA_VECTORS);
    T_EQ_INT(button("app i28l"), 1);
    T_EQ_INT(v[0].kind, SCT_FIRST);
    T_EQ_STR(v[0].label, with(T(gui_sweatbox_action_cleared), "ILS 28L"));
    T_ASSERT(button("rejoin") > 0);
    T_EQ_INT(sca_assigned(&w.s, SCA_HDG, back), 250);
    T_EQ_STR(back, "rejoin");
    memcpy(w.f.app, "R28LZ", 6);
    memcpy(w.a.approach, "R28LZ", 6);
    T_EQ_STR(label_of("app r28lz"), with(T(gui_sweatbox_action_cleared), "RNAV Z 28L"));

    arrival();
    w.a.app_cleared = 1; /* cleared, and then taken off it by a heading: it waits to be told again */
    T_EQ_INT(sca_state(&w.s), SCA_APPROACH);
    T_ASSERT(button("capp") > 0);
    w.a.lnav = LNAV_OFF;
    w.a.fms_leg = -1;
    T_EQ_INT(sca_state(&w.s), SCA_VECTORS);
    T_EQ_INT(button("app i28l"), 1);

    arrival();
    w.a.lnav = LNAV_HOLD;
    T_ASSERT(button("xhold") == 0 && !in_menu("xhold")); /* its plan was changed and has no hold there: refused */
    w.f.leg[w.a.fms_leg].flags |= V2_SBX_L_HOLD;
    T_EQ_INT(sca_state(&w.s), SCA_HOLDS);
    T_ASSERT(button("xhold") == 1 && button("efc ") > 0);
    T_EQ_STR(label_of("xhold"), T(gui_sweatbox_action_leave_hold));

    arrival(); /* a hold that is still ahead can be taken back: a button for one that it was told, and the menu for any */
    leg("DB501", 2, V2_SBX_L_HOLD | V2_SBX_L_HERE, NAV_WORLD_LAT, NAV_WORLD_LON + 0.45);
    T_EQ_INT(sca_state(&w.s), SCA_ARRIVES);
    T_ASSERT(button("xhold") > 0 && button("efc ") == 0 && button("hfix db501") == 0); /* it holds there already */
    T_EQ_STR(label_of("xhold"), with(T(gui_sweatbox_action_cancel_hold), "DB501"));
    w.f.leg[4].flags = V2_SBX_L_HOLD;
    T_ASSERT(button("xhold") == 0 && in_menu("xhold"));
    w.f.leg[4].sec = 4; /* where the missed approach ends */
    T_ASSERT(button("xhold") == 0 && !in_menu("xhold") && button("hfix db501") > 0);
    w.f.leg[4].sec = 2;
    w.f.leg[4].flags = V2_SBX_L_HOLD | V2_SBX_L_DONE;
    T_ASSERT(button("xhold") == 0 && !in_menu("xhold"));

    arrival(); /* near its top of descent, and nobody has told it to go down: that is what comes next */
    w.a.tod_nm10 = 137;
    T_ASSERT(!sca_wants_down(&w.a) && button("dvia") > 1); /* not yet */
    w.a.waits = V2_SBX_WAITS_YOU;
    T_ASSERT(sca_wants_down(&w.a) && button("dvia") == 1 && v[0].kind == SCT_FIRST);
    T_ASSERT(button("dm ") > 0 || button("cm ") > 0 || label_is(T(gui_sweatbox_action_descend)));
    w.a.tod_nm10 = -22; /* past it */
    T_ASSERT(sca_wants_down(&w.a) && button("dvia") == 1);
    w.f.star[0] = '\0'; /* no arrival to descend by: an altitude */
    T_ASSERT(button("dvia") == 0 && v[0].kind == SCT_FIRST);
    T_EQ_STR(v[0].label, T(gui_sweatbox_action_descend));
    w.a.lnav = LNAV_OFF; /* on a heading its plan says nothing */
    T_ASSERT(!sca_wants_down(&w.a));

    arrival(); /* beside its course: not just before a hold, nor once it has missed the approach */
    T_ASSERT(in_menu("offset "));
    w.f.leg[2].flags |= V2_SBX_L_HOLD;
    T_ASSERT(!in_menu("offset "));
    w.f.leg[2].flags = 0;
    w.a.missed = 1;
    T_ASSERT(!in_menu("offset "));

    arrival(); /* back on course: with nothing but its hold ahead there is none */
    w.a.lnav = LNAV_OFF;
    w.a.fms_leg = -1;
    w.f.nleg = 2;
    T_ASSERT(in_menu("rejoin"));
    w.f.leg[1].flags = V2_SBX_L_HOLD;
    T_ASSERT(!in_menu("rejoin"));

    one(SBX_ST_DEPARTING); /* a departure is one of the airport that it leaves: with none, there is none */
    w.s.data = 1;
    w.s.nav = nav;
    memcpy(w.a.dep, "XXDB", 5);
    T_ASSERT(in_menu("sid "));
    w.a.dep[0] = '\0';
    T_ASSERT(!in_menu("sid "));

    arrival(); /* missed: once more */
    w.a.missed = 1;
    T_EQ_INT(sca_state(&w.s), SCA_MISSED);
    T_EQ_INT(button("app i28l"), 1);
    memcpy(w.a.runway, "28L", 4); /* it flies the missed approach as published, or by a heading, and no circuit */
    T_ASSERT(button("mlt") == 0 && button("mrt") == 0);
    w.a.st = SBX_ST_UPWIND;
    T_ASSERT(button("app i28l") == 1 && button("mlt") == 0 && button("mrt") == 0);

    one(SBX_ST_UPWIND); /* an airliner that went around, and has no missed approach: it flies a circuit, on the side that is marked */
    memcpy(w.a.runway, "28L", 4);
    w.a.traffic = -1;
    T_EQ_INT(sca_state(&w.s), SCA_MISSED);
    T_ASSERT(button("mlt") == 2 && v[1].kind == SCT_ON && button("mrt") == 3 && v[2].kind == SCT_PLAIN && button("tc") == 0 && button("ext") == 0);
    w.a.traffic = 1;
    T_ASSERT(button("mlt") == 2 && v[1].kind == SCT_PLAIN && button("mrt") == 3 && v[2].kind == SCT_ON);

    arrival();
    w.s.data = 0; /* and without navigation data nothing that needs it */
    w.s.f = NULL;
    w.a.fms = 0;
    w.a.lnav = 0;
    T_ASSERT(button("dvia") == 0 && button("rejoin") == 0 && !in_menu("efc ") && !in_menu("dvia"));

    arrival();
    w.a.st = SBX_ST_FINAL;
    w.a.app_cleared = 1;
    at(NAV_WORLD_LAT - 0.01, NAV_WORLD_LON + 0.15);
    memcpy(w.a.runway, "28L", 4);
    T_EQ_INT(sca_state(&w.s), SCA_FINAL);
    T_ASSERT(sca_go_around(&w.s, &x));
    T_EQ_INT(sca_landings(&w.s, v), 0); /* nobody asks an airliner for a touch and go */
}

/* ---- what is likely ------------------------------------------------------------------------- */

static void test_runway(void)
{
    char z[SBX_NAME_MAX + 1];
    v2_sbx_aircraft all[3];
    arrival(); /* its plan says it, not the one in use and not the first of the airport */
    w.s.runway = "10R";
    sca_runway(&w.s, z);
    T_EQ_STR(z, "28L");
    one(SBX_ST_FLYING);
    w.s.runway = "10R";
    sca_runway(&w.s, z);
    T_EQ_STR(z, "10R");
    memcpy(w.a.runway, "16", 3); /* its own */
    vfr(0);
    w.a.st = SBX_ST_DOWNWIND;
    sca_runway(&w.s, z);
    T_EQ_STR(z, "16");
    one(SBX_ST_FLYING);
    sca_runway(&w.s, z);
    T_ASSERT(z[0] != '\0' && sbx_apt_find(&apt, SBX_RUNWAY, z, NULL) >= 0);

    arrival(); /* in the circuit of another one than its plan names */
    w.a.st = SBX_ST_DOWNWIND;
    w.a.traffic = -1;
    memcpy(w.a.runway, "10L", 4);
    sca_runway(&w.s, z);
    T_EQ_STR(z, "10L");

    arrival(); /* it went to the runway beside that of its approach, or circles to one: the clearance is for where it lands */
    w.a.app_cleared = 1;
    memcpy(w.a.runway, "16", 3);
    sca_runway(&w.s, z);
    T_EQ_STR(z, "16");
    w.a.app_cleared = 0;
    w.a.st = SBX_ST_FINAL;
    memcpy(w.a.runway, "28R", 4);
    sca_runway(&w.s, z);
    T_EQ_STR(z, "28R");
    T_ASSERT(sca_can(&w.s, "cl 28r"));

    one(SBX_ST_FINAL);
    memcpy(w.a.runway, "28L", 4);
    all[0] = all[1] = all[2] = w.a;
    all[1].session = 8;
    all[2].session = 9;
    memcpy(all[2].runway, "10L", 4);
    sca_in_use(all, 3, NULL, NULL, "XXDB", 0, 0, z);
    T_EQ_STR(z, "28L");
    sca_in_use(all, 0, NULL, NULL, "XXDB", 0, 0, z);
    T_EQ_STR(z, "");
    all[1].st = SBX_ST_PARKED; /* it says nothing about where one lands; and not the aircraft that asks */
    sca_in_use(all, 3, NULL, NULL, "XXDB", 7, 0, z);
    T_EQ_STR(z, "10L");
    all[2].weight = 'S'; /* where a small one goes says nothing to a jet, and something to another small one */
    sca_in_use(all, 3, NULL, NULL, "XXDB", 7, 0, z);
    T_EQ_STR(z, "28L");
    sca_in_use(all, 3, NULL, NULL, "XXDB", 7, 1, z);
    T_EQ_STR(z, "10L");

    one(SBX_ST_HOLD_SHORT); /* many take off from 28R; one is on its way to land on 28L, which only its approach says yet */
    memcpy(w.a.runway, "28R", 4);
    all[0] = all[1] = w.a;
    all[1].session = 8;
    one(SBX_ST_FLYING);
    memcpy(w.a.approach, "I28L", 5);
    all[2] = w.a;
    all[2].session = 9;
    sca_in_use(all, 3, NULL, NULL, "XXDB", 0, 0, z);
    T_EQ_STR(z, "28L");
    memcpy(all[2].arr, "XXNA", 5); /* but not here */
    sca_in_use(all, 3, NULL, NULL, "XXDB", 0, 0, z);
    T_EQ_STR(z, "28R");
}

/* Every plan leads here, to 28L. */
static const v2_sbx_fms *plan_of(const sbxc *box, uint64_t session)
{
    static v2_sbx_fms f;
    (void)box;
    memset(&f, 0, sizeof f);
    f.session = session;
    memcpy(f.arr, session == 11 ? "XXNA" : "XXDB", 5);
    if (session != 11)
        memcpy(f.rwy_arr, "28L", 4);
    return &f;
}

/* The runway for the next arrival: what the plans of the others say, and what was said to one of them. */
static void test_landing(void)
{
    static const struct { const char *line, *rw; } T[] = {
        {"app i28l", "28L"}, {"app 28r xxabc", "28R"}, {"app i28l vectors", "28L"}, {"app ils 28l", "28L"}, {"expect i10l", "10L"}, {"expect visual 28r", "28R"},
        {"ptac 250 3000 i28l", "28L"}, {"ptac 280 28r", "28R"}, {"loc 28l", "28L"}, {"visual 28l behind ein10", "28L"}, {"cl 28r", "28R"}, {"star xxab1a 28l", "28L"},
        {"star xxab10r 28l", "28L"}, {"rwy 28r", "28R"}, {"erd 16", "16"}, {"ef 28l", "28L"}, {"return i28l", "28L"}, {"sidestep 28r", "28R"}, {"circle 16", "16"},
        {"fh 280", ""}, {"cm 10", ""}, {"star xxab10r", ""}, {"visual behind ein10", ""}, {"app", ""}, {"app 05", ""}, {"dct xx28l", ""}, {"", ""}, {"nothing 28l", ""}};
    v2_sbx_aircraft all[3];
    char z[SBX_NAME_MAX + 1];
    size_t i;
    one(SBX_ST_FLYING);
    for (i = 0; i < sizeof T / sizeof *T; i++) {
        T_ASSERT(sca_lands_on(T[i].line, &w.a, &apt, "XXDB", z) == (T[i].rw[0] != '\0'));
        T_EQ_STR(z, T[i].rw);
    }
    memcpy(w.a.approach, "I10R", 5); /* the one that it expects */
    T_ASSERT(sca_lands_on("app", &w.a, &apt, "XXDB", z));
    T_EQ_STR(z, "10R");
    memcpy(w.a.arr, "XXNA", 5); /* another airport's 28L, unless it comes back */
    T_ASSERT(!sca_lands_on("app i28l", &w.a, &apt, "XXDB", z) && sca_lands_on("return 28l", &w.a, &apt, "XXDB", z));
    one(SBX_ST_HOLD_SHORT); /* where it takes off */
    T_ASSERT(!sca_lands_on("rwy 28r", &w.a, &apt, "XXDB", z));

    one(SBX_ST_HOLD_SHORT);
    memcpy(w.a.runway, "28R", 4);
    all[0] = all[1] = w.a;
    all[1].session = 8;
    one(SBX_ST_FLYING);
    w.a.fms = 3;
    all[2] = w.a;
    all[2].session = 9;
    sca_in_use(all, 3, NULL, NULL, "XXDB", 0, 0, z);
    T_EQ_STR(z, "28R"); /* nothing is known of its plan */
    sca_in_use(all, 3, NULL, plan_of, "XXDB", 0, 0, z);
    T_EQ_STR(z, "28L");
    all[2].session = 11; /* a plan to another airport */
    sca_in_use(all, 3, NULL, plan_of, "XXDB", 0, 0, z);
    T_EQ_STR(z, "28R");
    all[2].session = 9;
    all[1] = all[2]; /* two plan it; one is on final to 10R */
    all[1].session = 8;
    one(SBX_ST_FINAL);
    memcpy(w.a.runway, "10R", 4);
    all[0] = w.a;
    sca_in_use(all, 3, NULL, plan_of, "XXDB", 0, 0, z);
    T_EQ_STR(z, "10R");
}

/* ---- numbers ---------------------------------------------------------------------------------- */

static sca_numbers num(const char *h, const char *a, const char *s)
{
    sca_numbers n;
    memset(&n, 0, sizeof n);
    memcpy(n.hdg, h, strlen(h));
    memcpy(n.alt, a, strlen(a));
    memcpy(n.spd, s, strlen(s));
    return n;
}

static void test_numbers(void)
{
    static const struct { int which, from, by, to; } STEP[] = {
        {SCA_HDG, 250, 1, 260}, {SCA_HDG, 253, 1, 260}, {SCA_HDG, 253, -1, 250}, {SCA_HDG, 360, 1, 10}, {SCA_HDG, 10, -1, 360},
        {SCA_ALT, 3000, 1, 3500}, {SCA_ALT, 5000, 1, 6000}, {SCA_ALT, 5000, -1, 4500}, {SCA_ALT, 6000, -1, 5000}, {SCA_ALT, 500, -1, 500},
        {SCA_SPD, 180, 1, 190}, {SCA_SPD, 184, -1, 180}, {SCA_SPD, 40, -1, 40}};
    static const struct { int which; const char *z; int ok; } OK[] = {
        {SCA_HDG, "250", 1}, {SCA_HDG, "361", 0}, {SCA_HDG, "-1", 0}, {SCA_HDG, "", 0}, {SCA_HDG, "x", 0},
        {SCA_ALT, "3000", 1}, {SCA_ALT, "fl120", 1}, {SCA_ALT, "FL120", 1}, {SCA_ALT, "fl", 0}, {SCA_ALT, "20", 0}, {SCA_ALT, "99000", 0},
        {SCA_SPD, "180", 1}, {SCA_SPD, "5", 0}, {SCA_SPD, "1800", 0}, {SCA_SPD, "18o", 0}};
    sca_action go, x;
    char said[160];
    sca_numbers n;
    size_t i;
    for (i = 0; i < sizeof STEP / sizeof STEP[0]; i++)
        T_EQ_INT(sca_step(STEP[i].which, STEP[i].from, STEP[i].by), STEP[i].to);
    for (i = 0; i < sizeof OK / sizeof OK[0]; i++)
        T_EQ_INT(sca_number_ok(OK[i].which, OK[i].z) != 0, OK[i].ok);

    arrival();
    w.a.lnav = LNAV_OFF;
    w.a.fms_leg = -1;
    n = num("250", "3000", "");
    T_EQ_INT(sca_filled(&n), SCA_HDG | SCA_ALT);
    T_ASSERT(button("app i28l") == 1);
    go = v[0];
    /* the vector to final, in one breath */
    T_EQ_INT(sca_with(&w.s, &go, &n, &x), SCA_HDG | SCA_ALT);
    T_EQ_STR(x.line, "ptac 250 3000 i28l");
    T_ASSERT(strstr(x.label, "250") != NULL && strstr(x.label, "3000") != NULL && strstr(x.label, "ILS 28L") != NULL);
    n = num("250", "", "180");
    T_EQ_INT(sca_with(&w.s, &go, &n, &x), SCA_HDG | SCA_SPD);
    T_EQ_STR(x.line, "fh 250; app i28l vectors; spd 180");
    n = num("", "3000", "");
    T_EQ_INT(sca_with(&w.s, &go, &n, &x), SCA_ALT);
    T_EQ_STR(x.line, "app i28l; cm 3000");
    n = num("", "", "");
    T_EQ_INT(sca_with(&w.s, &go, &n, &x), 0);
    T_EQ_STR(x.line, go.line);
    /* what is still to be completed comes last */
    n = num("", "fl120", "250");
    T_ASSERT(button("dct ") > 0);
    go = v[button("dct ") - 1u];
    T_EQ_INT(sca_with(&w.s, &go, &n, &x), SCA_ALT | SCA_SPD);
    T_EQ_STR(x.line, "cm fl120; spd 250; dct ");
    /* from the lists of its flight plan: a procedure with a way into it. The heading goes along with vectors only */
    n = num("250", "3000", "210");
    T_EQ_INT(sca_procedure(&w.s, "app", "i28l", "vectors", "", "ILS 28L", &n, &x), SCA_HDG | SCA_ALT | SCA_SPD);
    T_EQ_STR(x.line, "ptac 250 3000 i28l; spd 210");
    T_EQ_INT(sca_procedure(&w.s, "app", "i28l", "nolda", "", "ILS 28L via NOLDA", &n, &x), SCA_ALT | SCA_SPD);
    T_EQ_STR(x.line, "app i28l nolda; cm 3000; spd 210");
    T_ASSERT(strstr(x.label, "3000") != NULL && strstr(x.label, "210") != NULL && strstr(x.label, "250") == NULL && strstr(x.label, "ILS 28L via NOLDA") != NULL);
    T_EQ_INT(sca_procedure(&w.s, "expect", "i28l", "vectors", "", "ILS 28L", &n, &x), SCA_HDG | SCA_ALT | SCA_SPD);
    T_EQ_STR(x.line, "expect i28l vectors; fh 250; cm 3000; spd 210");
    T_ASSERT(sca_say_numbers(&w.s, &n, 0, &go) != 0);
    (void)text_snprintf(said, sizeof said, T(gui_sweatbox_action_expect_with), go.label, "ILS 28L");
    T_EQ_STR(x.label, said);
    T_EQ_INT(sca_procedure(&w.s, "star", "lumi2r", "lumix", "28l", "LUMI2R", &n, &x), SCA_ALT | SCA_SPD);
    T_EQ_STR(x.line, "star lumi2r.lumix 28l; cm 3000; spd 210");
    n = num("250", "", "");
    T_EQ_INT(sca_procedure(&w.s, "app", "i28l", "vectors", "", "ILS 28L", &n, &x), SCA_HDG);
    T_EQ_STR(x.line, "fh 250; app i28l vectors");
    n = num("", "4000", "");
    T_EQ_INT(sca_procedure(&w.s, "app", "i28l", "vectors", "", "ILS 28L", &n, &x), SCA_ALT);
    T_EQ_STR(x.line, "app i28l vectors; cm 4000");
    n = num("", "", "");
    T_EQ_INT(sca_procedure(&w.s, "app", "i28l", "vectors", "", "ILS 28L", &n, &x), 0);
    T_EQ_STR(x.line, "app i28l vectors");
    T_EQ_STR(x.label, "ILS 28L");
    w.a.st = SBX_ST_DEPARTING; /* just off the ground it does not turn, and the clearance would take the heading's place */
    w.a.alt_ft = 500;
    n = num("250", "4000", "");
    T_EQ_INT(sca_procedure(&w.s, "app", "i28l", "vectors", "", "ILS 28L", &n, &x), SCA_ALT);
    /* cleared by the runway only, as one by sight is, it goes straight to the final: a heading would not last */
    one(SBX_ST_FLYING);
    vfr(0);
    w.s.data = 1;
    w.s.nav = nav;
    memcpy(w.a.runway, "28L", 4);
    T_ASSERT(in_menu("app 28l"));
    for (i = 0; i < SCA_ALL - 1u && strcmp(v[i].line, "app 28l") != 0; i++) {}
    go = v[i];
    T_EQ_INT(go.takes & (SCA_HDG | SCA_ALT | SCA_SPD), SCA_ALT | SCA_SPD);
    /* and alone */
    arrival();
    n = num("30", "3000", "180");
    T_EQ_INT(sca_say_numbers(&w.s, &n, 0, &x), SCA_HDG | SCA_ALT | SCA_SPD);
    T_EQ_STR(x.line, "fh 030; cm 3000; spd 180");
    T_EQ_INT(sca_say_numbers(&w.s, &n, -1, &x), SCA_HDG | SCA_ALT | SCA_SPD);
    T_EQ_STR(x.line, "tl 030; cm 3000; spd 180");
    n = num("999", "", "");
    T_EQ_INT(sca_say_numbers(&w.s, &n, 0, &x), 0);

    one(SBX_ST_TAKEOFF); /* it rolls: an altitude, unless it stays in the circuit, which has its own */
    T_ASSERT(in_menu("cm "));
    w.a.traffic = -1;
    T_ASSERT(!in_menu("cm "));

    one(SBX_ST_POSITION); /* at the runway: the heading after the take-off, and no other number */
    memcpy(w.a.runway, "28R", 4);
    n = num("310", "", "");
    T_ASSERT(button("cto") == 1);
    go = v[0];
    T_EQ_INT(sca_with(&w.s, &go, &n, &x), SCA_HDG);
    T_EQ_STR(x.line, "cto 310");
    T_EQ_INT(sca_say_numbers(&w.s, &n, 0, &x), 0);
}

/* ---- all of them ------------------------------------------------------------------------------------- */

/* The same thing, whatever the state: a command for an aircraft, no two alike, one blue at most and that first, and a line that
 * asks for more ends in a blank. */
static void sound(const sca_action *o, size_t n, int buttons)
{
    size_t i, j;
    for (i = 0; i < n; i++) {
        const sbx_cmd *c = sbx_cmd_find(o[i].line, strcspn(o[i].line, " "));
        T_ASSERT(o[i].label[0] != '\0' && o[i].group >= 0 && o[i].group < SCA_GROUPS);
        T_ASSERT(strchr(o[i].label, '%') == NULL); /* everything is filled in */
        if (o[i].what == SCA_ENTERS)
            T_ASSERT(buttons && o[i].line[0] == '\0');
        else if (o[i].what == SCA_PLAN) /* that is a field of the window */
            T_ASSERT(!buttons && o[i].line[0] == '\0');
        else
            T_ASSERT(c != NULL && (c->flags & SBX_C_AIRCRAFT) && sca_can(&w.s, o[i].line));
        T_ASSERT(o[i].kind != SCT_FIRST || (buttons && i == 0));
        for (j = 0; j < i; j++) {
            T_ASSERT(strcmp(o[i].line, o[j].line) != 0);
            if (strcmp(o[i].label, o[j].label) == 0)
                T_EQ_STR(o[i].line, o[j].line);
        }
    }
}

static void test_all(void)
{
    static sca_action few[SCA_BUTTONS], all[SCA_ALL];
    unsigned bits;
    int st, seen[SCA_STATES] = {0};
    for (st = 1; st < SBX_ST_COUNT; st++)
        for (bits = 0; bits < 512u; bits++) {
            size_t i, j, n, m;
            sca_action x;
            if (bits & 1u)
                arrival();
            else
                one(st);
            w.a.st = (uint8_t)st;
            w.a.on_ground = st < SBX_ST_DEPARTING || st >= SBX_ST_LANDING;
            if (bits & 2u)
                vfr((bits & 4u) != 0);
            w.a.cleared_takeoff = (bits & 8u) != 0;
            w.a.lnav = (uint8_t)(bits >> 4 & 3u);
            w.a.app_cleared = (bits & 64u) != 0;
            w.a.missed = (bits & 128u) != 0;
            if (bits & 256u) {
                memcpy(w.a.runway, "28R", 4);
                memcpy(w.a.hold_short, "16", 3);
            }
            seen[sca_state(&w.s)] = 1;
            n = sca_actions(&w.s, few);
            T_ASSERT(n <= SCA_BUTTONS);
            sound(few, n, 1);
            m = sca_all(&w.s, all, SCA_ALL);
            T_ASSERT(m > n && m < SCA_ALL); /* there is room for more */
            sound(all, m, 0);
            for (i = 0; i < n; i++) { /* the menu has every button */
                for (j = 0; j < m && strcmp(all[j].line, few[i].line) != 0; j++) {}
                T_ASSERT(j < m || few[i].what == SCA_ENTERS);
            }
            for (i = 1; i < m; i++) /* in its groups */
                T_ASSERT(all[i].group >= all[i - 1u].group);
            if (sca_go_around(&w.s, &x))
                T_ASSERT(!w.a.on_ground && x.line[0] != '\0');
        }
    T_ASSERT(seen[SCA_PARKED] && seen[SCA_READY] == 0 && seen[SCA_CROSSES] && seen[SCA_V_FINAL] && seen[SCA_HOLDS] && seen[SCA_VECTORS]);
}

/* Every command that an aircraft can be told is somewhere in the menu, in some state; only those for looking for faults are not. */
static void test_complete(void)
{
    static sca_action all[SCA_ALL];
    const sbx_cmd *c;
    size_t i, k, n;
    int st;
    static char have[256];
    memset(have, 0, sizeof have);
    static const char *const TOLD[4] = {"", "m2", "at xdb fh 100", "hold"};
    static const int NOSE[SBX_ST_COUNT] = {[SBX_ST_CROSSWIND] = -90, [SBX_ST_DOWNWIND] = 180, [SBX_ST_BASE] = 90};
    for (st = 1; st < SBX_ST_COUNT; st++)
        for (k = 0; k < 1024u; k++) {
            const int two = (k & 128u) != 0;
            const char *const rw = k & 512u ? "10R" : "28L"; /* the runway across is far behind one of the thresholds */
            if (k & 1u)
                arrival();
            else
                one(st);
            w.a.st = (uint8_t)st;
            w.a.on_ground = st < SBX_ST_DEPARTING || st >= SBX_ST_LANDING;
            if (k & 2u)
                vfr((k & 4u) != 0);
            w.a.lnav = (uint8_t)(k >> 3 & 3u);
            w.a.app_cleared = (k & 32u) != 0;
            w.a.fms_leg = w.a.lnav == LNAV_ON ? w.a.fms_leg : -1;
            if (k & 64u) { /* on its approach, and one that leaves */
                w.a.fms_leg = 2;
                w.f.leg[1].flags = V2_SBX_L_DONE;
                w.f.leg[2].flags = V2_SBX_L_ACTIVE;
            } else if (k & 32u) {
                memcpy(w.f.sid, "LUMI1A", 7);
                memcpy(w.a.dep, "XXDB", 5);
                w.f.leg[1].sec = 1;
                w.f.leg[1].alt = SBX_ALT_ABOVE;
                w.f.leg[1].alt1 = 9000;
            }
            if (!(k & 1u)) { /* nothing filed yet, and the data is there */
                w.s.data = 1;
                memcpy(w.a.dep, "XXDB", 5);
                memcpy(w.a.arr, "XXNA", 5);
            }
            taxies(rw, two ? "16" : "");
            memcpy(w.a.hold_short, two ? "16" : rw, two ? 3 : 4);
            w.a.cleared_takeoff = (k & 64u) != 0;
            w.a.clearance = V2_SBX_CLR_WAITS;
            w.a.traffic = k & 64u ? 0 : -1;
            w.a.landing = (uint8_t)(two ? SBX_LAND_STOP_GO : SBX_LAND_FULL_STOP);
            w.s.told = TOLD[k >> 8 & 3u];
            w.s.told_s = 2.0;
            nose(NOSE[st]);
            if (!w.a.on_ground)
                out_on(rw, 12.0);
            n = sca_all(&w.s, all, SCA_ALL);
            for (i = 0; i < n; i++) {
                c = sbx_cmd_find(all[i].line, strcspn(all[i].line, " "));
                if (c != NULL && (size_t)(c - sbx_cmd_at(0)) < sizeof have)
                    have[c - sbx_cmd_at(0)] = 1;
                if (all[i].what == SCA_PLAN) /* the text that it opens is sent as one of these */
                    have[sbx_cmd_find("fp", 2) - sbx_cmd_at(0)] = have[sbx_cmd_find("vp", 2) - sbx_cmd_at(0)] = 1;
                if (all[i].what == SCA_CLEARANCE) /* so is the form */
                    have[sbx_cmd_find("clr", 3) - sbx_cmd_at(0)] = 1;
            }
        }
    for (i = 0; i < sbx_cmd_count(); i++) {
        c = sbx_cmd_at(i);
        if (!(c->flags & SBX_C_AIRCRAFT) || (c->flags & (SBX_C_HIDDEN | SBX_C_LOOKS)) || c->group == SBX_G_DEBUG || have[i])
            continue;
        T_EQ_STR(c->name, "in the menu");
    }
}

/* In every language of this build: a translation has its places for a value written in another way. */
static void test_languages(void)
{
    static sca_action all[SCA_ALL];
    const text_lang was = text_lang_now;
    text_lang l;
    for (l = 0; l < TEXT_LANGS; l++) {
        sca_action x;
        sca_numbers n;
        text_lang_set(l);
        one(SBX_ST_HOLD_SHORT);
        memcpy(w.a.runway, "28L", 4);
        memcpy(w.a.hold_short, "28L", 4);
        sound(all, sca_all(&w.s, all, SCA_ALL), 0);
        T_ASSERT(strstr(label_of("cto"), "28L") != NULL);
        n = num("250", "", "");
        T_ASSERT(button("cto") > 0 && sca_with(&w.s, &v[button("cto") - 1u], &n, &x) == SCA_HDG);
        T_ASSERT(strstr(x.label, "250") != NULL && strstr(x.label, "28L") != NULL && strchr(x.label, '%') == NULL);
        one(SBX_ST_FLYING);
        w.s.runway = "28L";
        n = num("250", "3000", "180");
        T_ASSERT(sca_say_numbers(&w.s, &n, 0, &x) != 0 && strstr(x.label, "250") != NULL && strchr(x.label, '%') == NULL);
        sound(all, sca_all(&w.s, all, SCA_ALL), 0);
    }
    text_lang_set(was);
}

static void test_match(void)
{
    sca_action x;
    memset(&x, 0, sizeof x);
    memcpy(x.label, "Cleared ILS 28L", 16);
    memcpy(x.line, "app i28l", 9);
    T_ASSERT(sca_match(&x, "") && sca_match(&x, "ils") && sca_match(&x, "28 cle") && sca_match(&x, "APP I2") && sca_match(&x, "  ils "));
    T_ASSERT(!sca_match(&x, "eared") && !sca_match(&x, "ils 28r") && !sca_match(&x, "app r"));
    /* the command itself, before how it is called, before how its command begins */
    T_ASSERT(sca_meant(&x, "app ") == 3 && sca_meant(&x, "cleared i") == 2 && sca_meant(&x, "ap") == 1 && sca_meant(&x, "app i") == 1);
    T_ASSERT(sca_meant(&x, "ils") == 0 && sca_meant(&x, "") == 0 && sca_meant(&x, "app i28l and more") == 0);
}

void suite_gui_sbxact(void)
{
    sbx_apt_init(&apt);
    nav = nav_world();
    T_ASSERT(nav != NULL && nav_world_apt(&apt) == 0);
    T_CASE("sbxact: on the ground");
    test_ground();
    T_CASE("sbxact: the pattern");
    test_pattern();
    T_CASE("sbxact: the choices about the circuit");
    test_circuit();
    T_CASE("sbxact: landing behind another one");
    test_land_behind();
    T_CASE("sbxact: by a flight plan");
    test_plan();
    T_CASE("sbxact: the runway that is likely");
    test_runway();
    T_CASE("sbxact: the runway for the next arrival");
    test_landing();
    T_CASE("sbxact: numbers");
    test_numbers();
    T_CASE("sbxact: every state");
    test_all();
    T_CASE("sbxact: every command");
    test_complete();
    T_CASE("sbxact: found by typing");
    test_match();
    T_CASE("sbxact: in every language");
    test_languages();
    sbx_apt_free(&apt);
    sbx_nav_drop(nav);
}
