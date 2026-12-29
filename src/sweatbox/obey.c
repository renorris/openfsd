/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The commands (cmd.h has the table): what each one asks of the aircraft, and
 * when it cannot be done. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "sweatbox/obey.h"
#include "text/sweatbox.h"

#define IDENT_S 20.0
#define SKIP_MAX_S 1800
#define IN_MAX_S 86400

static text_lang lang(const call *k) { return k->s->cfg.lang; }

/* ---- words ----------------------------------------------------------------------- */

static int blank(char c)
{
    return c == ' ' || c == '\t';
}

const char *next_word(const char *p, char *out, size_t cap)
{
    size_t n = 0, k = 0;
    while (blank(*p))
        p++;
    for (; p[n] != '\0' && !blank(p[n]); n++)
        if (k + 1u < cap)
            out[k++] = p[n];
    if (cap > 0) {
        out[k] = '\0';
        if (k < n)
            sbxt_mend(out, cap);
    }
    p += n;
    while (blank(*p))
        p++;
    return p;
}

int word_num(const char *w, double min, double max, double *out)
{
    double v;
    char lead[40];
    if (w[0] == '.' && strlen(w) < sizeof lead - 1u) { /* ".5" */
        lead[0] = '0';
        copy_str(lead + 1, sizeof lead - 1u, w);
        w = lead;
    }
    if (slice_to_double(slice_cstr(w), &v) != 0 || !(v >= min && v <= max))
        return -1;
    *out = v;
    return 0;
}

#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void tell(call *k, const char *fmt, ...)
{
    char text[SAY_MAX];
    va_list ap;
    va_start(ap, fmt);
    text_vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    sbxt_mend(text, sizeof text);
    if (k->out != NULL && k->s->looks >= 0) /* else what it did not find is not worth telling: too_much */
        k->out(k->ctx, text);
}

static int no_because(call *k, const char *why)
{
    tell(k, "%s", why);
    return -1;
}

static int no(call *k, text_ref why) { return no_because(k, text_get(lang(k), why)); }

/* The same, with what the aircraft is doing now in front. Not for a command that has waited: what several
 * aircraft answer to it is told once, and has to be the same for that. */
static int no_now(call *k, text_ref why)
{
    if (k->s->queued)
        return no(k, why);
    tell(k, TL(lang(k), sweatbox_refused_now), k->c->pub.status, text_get(lang(k), why));
    return -1;
}

static int too_long(call *k)
{
    tell(k, TL(lang(k), sweatbox_refused_too_long), SBX_LINE_MAX);
    return -1;
}

/* The same, with the command itself in the example: "A heading is 0 to 360, for example: fh 120". */
#define NO_EXAMPLE(k, why) (tell((k), TL(lang(k), why), (k)->cmd->name), -1)

/* A heading as the operator says it, magnetic: 0..360. */
static int heading(const call *k, const char *w, double *true_deg)
{
    int v;
    if (slice_to_int(slice_cstr(w), 0, 360, &v) != 0)
        return -1;
    *true_deg = to_true(k->s, v);
    return 0;
}

static double agl(const call *k)
{
    return k->c->pub.alt_ft - sim_field(k->s);
}

static int airborne(const ac *c)
{
    return !c->pub.on_ground;
}

/* Landing or about to: on final or on the way there. */
static int arriving(const ac *c)
{
    return airborne(c) && (c->nav == NAV_LEG || c->nav == NAV_PATH);
}

/* On the ground, with a landing or takeoff in progress. */
static int rolling(const ac *c)
{
    return c->pub.on_ground && c->way == NULL && (c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_TAKEOFF);
}

static const char *runway_of(const call *k)
{
    return k->c->rw_surf >= 0 ? rw_name(&k->s->g, k->c->rw_surf, k->c->rw_end) : "";
}

/* Leaves whatever it flew, and does not sink any further. */
static void break_off(call *k)
{
    ac *c = k->c;
    double low = sim_field(k->s) + 500.0;
    if (c->nav == NAV_LEG || c->nav == NAV_PATH || c->nav == NAV_SPOT) {
        int down = c->leg == SBX_ST_FINAL || c->leg == SBX_ST_BASE || c->nav == NAV_SPOT || c->pub.vs_fpm < -200.0;
        if (down)
            c->hold_alt = fmax(floor(c->pub.alt_ft / 100.0 + 0.5) * 100.0, low);
        pattern_leave(c);
        c->pub.st = SBX_ST_FLYING;
    }
    c->man = MAN_NONE;
}

void obey_say(call *k, const char *text) { tell(k, "%s", text); }
int obey_no(call *k, text_ref why) { return no(k, why); }
int obey_no_now(call *k, text_ref why) { return no_now(k, why); }
void obey_break_off(call *k) { break_off(k); }

/* ---- on the ground ------------------------------------------------------------------ */

/* On final, or on its way there. */
static int to_land(const ac *c)
{
    return on_final(c) || (c->nav == NAV_PATH && c->leg == SBX_ST_FINAL && airborne(c));
}

static int do_taxi(call *k)
{
    ac *c = k->c;
    char note[sizeof c->way->note] = "";
    if (airborne(c) && !to_land(c))
        return no_now(k, TR(sweatbox_refused_taxi_when));
    if (c->pub.st == SBX_ST_TAKEOFF)
        return no_now(k, TR(sweatbox_refused_taxi_takeoff));
    if ((airborne(c) || rolling(c)) && c->pub.landing != SBX_LAND_FULL_STOP)
        return no(k, TR(sweatbox_refused_taxi_full_stop));
    if (strlen(k->args) > SBX_LINE_MAX)
        return too_long(k);
    if (airborne(c)) {
        if (ground_taxi_then(k->s, c, k->args, k->err, sizeof k->err, note, sizeof note) != 0)
            return no_because(k, k->err);
        if (note[0] != '\0')
            tell(k, "%s", note);
        return 0;
    }
    if (ground_taxi(k->s, c, k->args, k->err, sizeof k->err, note, sizeof note) != 0)
        return no_because(k, k->err);
    if (c->pub.st == SBX_ST_STOPPED || c->pub.st == SBX_ST_CLEAR)
        c->pub.st = SBX_ST_TAXI;
    c->waiting_go = 0;
    c->lahso = c->pub.st == SBX_ST_LANDING ? c->lahso : -1;
    if (note[0] != '\0')
        tell(k, "%s", note);
    return 0;
}

static int do_push(call *k)
{
    ac *c = k->c;
    if (airborne(c) || c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_TAKEOFF || c->pub.st == SBX_ST_STOPPED)
        return no_now(k, TR(sweatbox_refused_push_when));
    if (ac_fps(c) > 0.5)
        return no_now(k, TR(sweatbox_refused_push_moving));
    if (strlen(k->args) > SBX_LINE_MAX)
        return too_long(k);
    if (ground_push(k->s, c, k->args, k->err, sizeof k->err) != 0)
        return no_because(k, k->err);
    c->waiting_go = 0;
    return 0;
}

static int do_hold(call *k)
{
    ac *c = k->c;
    if (airborne(c))
        return nav_hold(k);
    if (c->way == NULL || c->pub.st == SBX_ST_LANDING)
        return no_now(k, TR(sweatbox_refused_not_taxiing));
    if (c->stop)
        return no(k, TR(sweatbox_refused_holding_already));
    if (at_hold(c) >= 0)
        return no_now(k, TR(sweatbox_refused_standing_already));
    c->stop = 1;
    return 0;
}

static int do_res(call *k)
{
    ac *c = k->c;
    int h = airborne(c) ? -1 : at_hold(c);
    if (airborne(c))
        return no_now(k, TR(sweatbox_refused_not_on_ground));
    if (c->pub.st == SBX_ST_STOPPED && c->lahso >= 0) {
        c->lahso = -1;
        c->waiting_go = 0;
        c->pub.st = SBX_ST_LANDING;
        c->pause_s = 5.0;
        return 0;
    }
    if (c->stop) {
        c->stop = 0;
        return 0;
    }
    if (h >= 0) {
        if (c->way->hold[h].flags & H_DEPARTURE)
            return no(k, TR(sweatbox_refused_at_departure_runway));
        c->held &= ~(1u << h);
        return 0;
    }
    if (c->pub.st == SBX_ST_FOLLOW) {
        const ac *o = sim_get(k->s, c->behind);
        if (o == NULL)
            return no(k, TR(sweatbox_refused_waiting_behind_traffic));
        tell(k, TL(lang(k), sweatbox_refused_waiting_behind), o->pub.callsign);
        return -1;
    }
    return no_now(k, TR(sweatbox_refused_not_holding));
}

static int do_cross(call *k)
{
    ac *c = k->c;
    char w[SBX_NAME_MAX + 2];
    int surf, i, dep = 0;
    next_word(k->args, w, sizeof w);
    if (w[0] == '\0')
        return no(k, TR(sweatbox_refused_cross_what));
    if (airborne(c) && (i = nav_cross(k)) != NAV_NOT)
        return i;
    surf = sbx_apt_find(&k->s->apt, SBX_RUNWAY, w, NULL);
    if (surf < 0)
        surf = sbx_apt_find(&k->s->apt, SBX_TAXIWAY, w, NULL);
    if (surf < 0)
        surf = sbx_apt_find(&k->s->apt, SBX_HOLD, w, NULL);
    if (surf < 0) {
        tell(k, TL(lang(k), sweatbox_refused_cross_unknown), w);
        return -1;
    }
    surf = k->s->g.head[surf];
    if (c->pub.on_ground && c->pub.st == SBX_ST_STOPPED && c->lahso >= 0 && k->s->g.head[c->lahso] == surf)
        return do_res(k);
    if (c->pub.on_ground && c->way != NULL)
        for (i = 0; i < (int)c->way->nhold; i++) {
            const wayhold *h = &c->way->hold[i];
            if (!(c->held & (1u << i)) || h->surf < 0 || k->s->g.head[h->surf] != surf || h->s < c->s - 1.0)
                continue;
            if (h->flags & H_DEPARTURE) {
                dep = 1;
                continue;
            }
            c->held &= ~(1u << i);
            return 0;
        }
    if (dep)
        return no(k, TR(sweatbox_refused_at_departure_runway));
    tell(k, TL(lang(k), sweatbox_refused_cross_not_there), w);
    return -1;
}

static int do_nostop(call *k)
{
    ac *c = k->c;
    if (!(on_final(c) || (c->pub.on_ground && (c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_CLEARING))))
        return no_now(k, TR(sweatbox_refused_not_landing));
    c->no_stop = 1;
    return 0;
}

static int do_pass(call *k)
{
    ac *c = k->c;
    if (airborne(c) || c->way == NULL)
        return no_now(k, TR(sweatbox_refused_not_taxiing));
    if (c->behind == 0)
        return no(k, TR(sweatbox_refused_nobody_in_front));
    memmove(c->pass + 1, c->pass, sizeof c->pass - sizeof c->pass[0]);
    c->pass[0] = c->behind;
    c->behind = 0;
    c->gap_s = -1.0;
    return 0;
}

/* "15" or "normal" (0) behind the command. 1: nothing there. -1: neither. */
static int taxi_speed(call *k, int *kt)
{
    char w[10];
    next_word(k->args, w, sizeof w);
    if (w[0] == '\0')
        return 1;
    copy_upper(w, sizeof w, w);
    if (strcmp(w, "NORMAL") == 0) {
        *kt = 0;
        return 0;
    }
    if (slice_to_int(slice_cstr(w), SBX_TAXI_KT_MIN, SBX_TAXI_KT_MAX, kt) == 0)
        return 0;
    tell(k, TL(lang(k), sweatbox_refused_taxi_speed), SBX_TAXI_KT_MIN, SBX_TAXI_KT_MAX, k->cmd->name);
    return -1;
}

static int do_tspd(call *k)
{
    ac *c = k->c;
    int kt = 0, rc = taxi_speed(k, &kt), all = k->s->st.taxi_kt;
    if (rc < 0)
        return -1;
    if (rc == 0)
        c->taxi_kt = kt;
    else if (c->taxi_kt > 0 || all > 0)
        tell(k, TL(lang(k), sweatbox_answer_own_taxi_speed), c->taxi_kt > 0 ? c->taxi_kt : all);
    else
        tell(k, TL(lang(k), sweatbox_answer_own_taxi_speed_normal), (int)c->t->taxi_kt);
    return 0;
}

static int do_taxispeed(call *k)
{
    int kt = 0, rc = taxi_speed(k, &kt);
    if (rc < 0)
        return -1;
    if (rc == 0)
        k->s->st.taxi_kt = kt;
    if (k->s->st.taxi_kt > 0)
        tell(k, TL(lang(k), sweatbox_answer_taxi_speed), k->s->st.taxi_kt);
    else
        tell(k, "%s", TL(lang(k), sweatbox_answer_taxi_speed_normal));
    return 0;
}

/* ---- taking off ------------------------------------------------------------------------ */

static int past_line(const ac *c)
{
    unsigned i;
    if (c->way == NULL)
        return c->pub.st == SBX_ST_POSITION;
    for (i = 0; i < c->way->nhold; i++)
        if (c->way->hold[i].flags & H_DEPARTURE)
            return c->s > c->way->hold[i].s + 1.0;
    return 1; /* it began on the runway */
}

/* It is not on its way to a runway, nor on it: why neither pos nor cto can be. */
static int not_departing(call *k, text_ref taxi_first)
{
    const ac *c = k->c;
    if (airborne(c))
        return no_now(k, TR(sweatbox_refused_not_on_ground));
    if (c->pub.st == SBX_ST_TAKEOFF && !c->abort)
        return no(k, TR(sweatbox_refused_taking_off));
    if (c->pub.st == SBX_ST_STOPPED && c->pub.landing == SBX_LAND_STOP_GO)
        return no_now(k, TR(sweatbox_refused_go_again));
    return no_now(k, taxi_first);
}

static int do_pos(call *k)
{
    ac *c = k->c;
    int h;
    if (airborne(c) || !(c->pub.st == SBX_ST_TAXI || c->pub.st == SBX_ST_HOLD_SHORT || c->pub.st == SBX_ST_FOLLOW ||
                         c->pub.st == SBX_ST_POSITION))
        return not_departing(k, TR(sweatbox_refused_pos_when));
    if (c->pub.st == SBX_ST_POSITION) {
        if (!c->pub.cleared_takeoff)
            return no(k, TR(sweatbox_refused_pos_already));
        c->pub.cleared_takeoff = 0;
        c->line_up = 1;
        return 0;
    }
    if (c->way == NULL || c->way->dep_surf < 0)
        return no(k, TR(sweatbox_refused_pos_no_runway));
    h = next_hold(c);
    if (h >= 0 && !(c->way->hold[h].flags & H_DEPARTURE)) {
        if (c->way->hold[h].flags & H_CLEAR)
            return no(k, TR(sweatbox_refused_pos_clear_first));
        tell(k, TL(lang(k), sweatbox_refused_pos_not_there), c->way->hold[h].name, c->way->hold[h].name);
        return -1;
    }
    c->line_up = 1;
    c->pub.cleared_takeoff = 0;
    return 0;
}

static int do_hs(call *k)
{
    ac *c = k->c;
    unsigned i;
    if (!airborne(c) && (c->pub.st == SBX_ST_TAKEOFF || (c->pub.st == SBX_ST_POSITION && past_line(c))))
        return no(k, TR(sweatbox_refused_hs_past));
    if (airborne(c) || !(c->line_up || c->pub.cleared_takeoff))
        return no_now(k, TR(sweatbox_refused_hs_when));
    if (past_line(c))
        return no(k, TR(sweatbox_refused_hs_past));
    for (i = 0; i < c->way->nhold; i++)
        if ((c->way->hold[i].flags & H_DEPARTURE) && c->way->hold[i].s - c->s < stop_ft(ac_fps(c), 5.0))
            return no(k, TR(sweatbox_refused_hs_late));
    c->line_up = 0;
    c->pub.cleared_takeoff = 0;
    return 0;
}

static int clear_takeoff(call *k, int side)
{
    ac *c = k->c;
    char w[16];
    double hdg = -1.0;
    int runway_heading = 0;
    if (airborne(c) || !(c->pub.st == SBX_ST_TAXI || c->pub.st == SBX_ST_HOLD_SHORT || c->pub.st == SBX_ST_FOLLOW ||
                         c->pub.st == SBX_ST_POSITION))
        return not_departing(k, TR(sweatbox_refused_cto_when));
    if (c->rw_surf < 0 || (c->way != NULL && c->way->dep_surf < 0) || (c->way == NULL && c->pub.st != SBX_ST_POSITION))
        return no(k, TR(sweatbox_refused_cto_no_runway));
    if (side == 0) {
        next_word(k->args, w, sizeof w);
        runway_heading = w[0] != '\0' && heading(k, w, &hdg) != 0;
        if (runway_heading && !sbxt_ieq(slice_cstr(w), "rh")) /* this one says so itself */
            tell(k, "%s", TL(lang(k), sweatbox_answer_cto_runway_heading));
    }
    c->pub.cleared_takeoff = 1;
    c->pub.traffic = side;
    c->dep_hdg = hdg;
    nav_departs(k, runway_heading);
    return 0;
}

static int do_cto(call *k) { return clear_takeoff(k, 0); }
static int do_ctomlt(call *k) { return clear_takeoff(k, -1); }
static int do_ctomrt(call *k) { return clear_takeoff(k, 1); }

static int do_ctopp(call *k)
{
    ac *c = k->c;
    char w[16];
    double hdg = c->pub.hdg;
    if (c->t->engine != 'H')
        return no(k, TR(sweatbox_refused_not_helicopter));
    if (airborne(c) || c->pub.st == SBX_ST_TAKEOFF || c->pub.st == SBX_ST_LANDING || ac_fps(c) > 40.0)
        return no_now(k, TR(sweatbox_refused_ctopp_when));
    next_word(k->args, w, sizeof w);
    if (w[0] != '\0' && heading(k, w, &hdg) != 0) {
        tell(k, "%s", TL(lang(k), sweatbox_answer_ctopp_north));
        hdg = to_true(k->s, 360.0);
    }
    fly_lift(k->s, c, hdg);
    return 0;
}

static int do_ctoc(call *k)
{
    ac *c = k->c;
    if (airborne(c) || !(c->pub.cleared_takeoff || c->pub.st == SBX_ST_TAKEOFF))
        return no(k, TR(sweatbox_refused_not_cleared));
    if (c->pub.st == SBX_ST_TAKEOFF) {
        if (c->abort)
            return no(k, TR(sweatbox_refused_not_cleared));
        if (c->pub.gs_kt > 0.85 * c->t->rotate_kt)
            return no(k, TR(sweatbox_refused_ctoc_too_fast));
        c->abort = 1;
    }
    c->pub.cleared_takeoff = 0;
    if (!past_line(c))
        c->line_up = 0;
    return 0;
}

/* ---- in the air --------------------------------------------------------------------------- */

int obey_turn(call *k, double hdg, int dir)
{
    ac *c = k->c;
    if (c->pub.on_ground) {
        c->dep_hdg = hdg;
        c->pub.traffic = 0;
        return 0;
    }
    if (c->nav == NAV_LIFT) {
        c->want = hdg;
        return 0;
    }
    if (c->pub.st == SBX_ST_DEPARTING && agl(k) < 400.0) {
        if (c->nav == NAV_FMS)
            fly_heading(c, c->pub.hdg, 0);
        c->dep_hdg = hdg; /* turns once it is high enough */
        return 0;
    }
    break_off(k);
    c->dep_hdg = -1.0;
    fly_heading(c, hdg, dir);
    c->told_hdg = 1;
    return 0;
}

static int turn(call *k, int dir)
{
    ac *c = k->c;
    char w[16];
    double hdg;
    int before = c->pub.on_ground && (c->pub.st == SBX_ST_TAKEOFF), rc;
    if (c->pub.on_ground && !before)
        return no_now(k, TR(sweatbox_refused_not_flying));
    next_word(k->args, w, sizeof w);
    if (heading(k, w, &hdg) != 0)
        return dir != 0 && !before && (rc = nav_turn(k, dir)) != NAV_NOT ? rc : NO_EXAMPLE(k, sweatbox_refused_heading);
    return obey_turn(k, hdg, dir);
}

static int do_fh(call *k) { return turn(k, 0); }
static int do_tl(call *k) { return turn(k, -1); }
static int do_tr(call *k) { return turn(k, 1); }

static int do_fph(call *k)
{
    ac *c = k->c;
    if (!airborne(c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    break_off(k);
    c->dep_hdg = -1.0;
    if (c->nav != NAV_LIFT)
        /* where the nose is once the wings are level */
        fly_heading(c, sbx_norm360(c->pub.hdg + c->pub.turn_dps * fabs(c->pub.bank) / roll_rate(c) * 0.5), 0);
    c->told_hdg = 1;
    return 0;
}

int obey_altitude(call *k, double alt)
{
    ac *c = k->c;
    int up;
    if (alt < sim_field(k->s)) {
        tell(k, TL(lang(k), sweatbox_refused_below_field), alt, sim_field(k->s));
        return -1;
    }
    if (c->pub.on_ground) {
        c->dep_alt = alt;
        return 0;
    }
    up = alt > c->pub.alt_ft + 50.0;
    if (up && on_final(c)) {
        double hdg = c->pub.hdg;
        rwview rv;
        if (ground_rolling_view(k->s, c, &rv) == 0)
            hdg = rv.course;
        break_off(k);
        fly_heading(c, hdg, 0);
        c->told_hdg = 1;
        tell(k, TL(lang(k), sweatbox_answer_leaves_final), to_mag(k->s, hdg));
    }
    if (c->nav == NAV_SPOT)
        return no(k, TR(sweatbox_refused_landing));
    c->hold_alt = alt;
    fms_told_altitude(c, alt);
    return 0;
}

static int do_cm(call *k)
{
    ac *c = k->c;
    char w[16];
    double alt;
    int rc;
    if (c->pub.on_ground && c->pub.st != SBX_ST_TAKEOFF)
        return no_now(k, TR(sweatbox_refused_not_flying));
    if ((rc = nav_cm(k)) != NAV_NOT)
        return rc;
    next_word(k->args, w, sizeof w);
    if (word_num(w, -2000.0, 60000.0, &alt) != 0)
        return no(k, TR(sweatbox_refused_altitude));
    return obey_altitude(k, alt);
}

static int do_spd(call *k)
{
    ac *c = k->c;
    char w[16];
    double kt, can;
    int rc;
    if (c->pub.on_ground && c->pub.st != SBX_ST_TAKEOFF)
        return no_now(k, TR(sweatbox_refused_not_flying));
    if ((rc = nav_spd(k)) != NAV_NOT)
        return rc;
    next_word(k->args, w, sizeof w);
    if (word_num(w, 0.0, 2000.0, &kt) != 0)
        return NO_EXAMPLE(k, sweatbox_refused_speed);
    can = clampd(kt, fmax(c->t->min_kt, 1.0), sbx_type_max_kt(c->t, c->pub.alt_ft));
    if (fabs(can - kt) > 1.0)
        tell(k, TL(lang(k), sweatbox_answer_speed), kt, can);
    c->hold_kt = can;
    fms_told_speed(c);
    return 0;
}

/* "28R", "@GA1" or "53.4 -6.2" as a place on the map. */
static int place(call *k, xy *out)
{
    char a[32], b[32];
    rwview rv;
    double lat, lon;
    const char *p = next_word(k->args, a, sizeof a);
    next_word(p, b, sizeof b);
    if (a[0] == '@') {
        int i = sbx_apt_find(&k->s->apt, SBX_PARKING, a + 1, NULL);
        if (i < 0) {
            tell(k, TL(lang(k), sweatbox_refused_stand), a + 1);
            return -1;
        }
        *out = k->s->g.p[k->s->g.first[i]];
        return 0;
    }
    if (b[0] != '\0') {
        sbx_pt q;
        size_t n = strlen(a);
        if (n > 0 && a[n - 1u] == ',')
            a[n - 1u] = '\0';
        if (word_num(a, -89.0, 89.0, &lat) != 0 || word_num(b, -180.0, 180.0, &lon) != 0)
            return no(k, TR(sweatbox_refused_coordinates));
        q.lat = lat;
        q.lon = lon;
        *out = sbx_to_xy(&k->s->g.pl, q);
        if (fabs(out->x) > FAR_FT || fabs(out->y) > FAR_FT)
            return no(k, TR(sweatbox_refused_too_far));
        return 0;
    }
    if (a[0] == '\0')
        return no(k, TR(sweatbox_refused_place_which));
    if (rw_find(&k->s->g, a, &rv) != 0) {
        tell(k, TL(lang(k), sweatbox_refused_runway), a);
        return -1;
    }
    *out = rw_at(&rv, rv.thr, 0.0);
    return 0;
}

static int do_dct(call *k)
{
    xy to;
    int rc;
    if (!airborne(k->c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    if ((rc = nav_dct(k)) != NAV_NOT)
        return rc;
    if (place(k, &to) != 0)
        return -1;
    break_off(k);
    k->c->dep_hdg = -1.0;
    k->c->pub.st = SBX_ST_FLYING;
    fly_direct(k->c, to);
    return 0;
}

static int find_runway(call *k, rwview *rv)
{
    char w[16];
    next_word(k->args, w, sizeof w);
    if (w[0] == '\0')
        return NO_EXAMPLE(k, sweatbox_refused_runway_which);
    if (rw_find(&k->s->g, w, rv) != 0) {
        tell(k, TL(lang(k), sweatbox_refused_runway), w);
        return -1;
    }
    return 0;
}

static int enter(call *k, int side, int leg)
{
    rwview rv;
    ac *c = k->c;
    if (!airborne(c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    if (find_runway(k, &rv) != 0)
        return -1;
    c->dep_hdg = -1.0;
    c->lahso = -1;
    if (c->exit_to >= 0 && (rv.surf != c->rw_surf || rv.end != c->rw_end)) /* that was for the other runway */
        ground_any_exit(c);
    if (pattern_enter(k->s, c, &rv, side != 0 ? side : c->pub.traffic, leg) != 0)
        return no(k, TR(sweatbox_refused_unable));
    return 0;
}

static int do_elc(call *k) { return enter(k, -1, SBX_ST_CROSSWIND); }
static int do_eld(call *k) { return enter(k, -1, SBX_ST_DOWNWIND); }
static int do_elb(call *k) { return enter(k, -1, SBX_ST_BASE); }
static int do_erc(call *k) { return enter(k, 1, SBX_ST_CROSSWIND); }
static int do_erd(call *k) { return enter(k, 1, SBX_ST_DOWNWIND); }
static int do_erb(call *k) { return enter(k, 1, SBX_ST_BASE); }
static int do_ef(call *k) { return enter(k, 0, SBX_ST_FINAL); }

int obey_final(call *k, const rwview *rv)
{
    ac *c = k->c;
    int rc;
    c->dep_hdg = -1.0;
    c->lahso = -1;
    if (c->exit_to >= 0 && (rv->surf != c->rw_surf || rv->end != c->rw_end)) /* that was for the other runway */
        ground_any_exit(c);
    rc = pattern_app(k->s, c, rv);
    if (rc < 0)
        return no(k, TR(sweatbox_refused_unable));
    if (rc > 0)
        tell(k, "%s", TL(lang(k), sweatbox_answer_app_turns));
    return 0;
}

static int do_app(call *k)
{
    rwview rv;
    int rc;
    if (!airborne(k->c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    if ((rc = nav_app(k)) != NAV_NOT)
        return rc;
    if (find_runway(k, &rv) != 0)
        return -1;
    return obey_final(k, &rv);
}

static int do_orbit(call *k)
{
    ac *c = k->c;
    char w[16];
    int dir;
    next_word(k->args, w, sizeof w);
    dir = upper(w[0]) == 'L' ? -1 : upper(w[0]) == 'R' ? 1 : 0;
    if (!airborne(c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    if (dir == 0)
        return no(k, TR(sweatbox_refused_orbit_which));
    if (c->nav == NAV_SPOT)
        return no(k, TR(sweatbox_refused_landing));
    if (agl(k) < 300.0 || c->nav == NAV_LIFT)
        return no(k, TR(sweatbox_refused_orbit_low));
    if (c->nav == NAV_PATH) {
        break_off(k);
        fly_free(c);
    }
    c->dep_hdg = -1.0;
    c->man = MAN_ORBIT;
    c->man_dir = dir;
    c->man_n = 0;
    c->man_alt = c->leg == SBX_ST_FINAL || c->leg == SBX_ST_BASE ? c->pub.alt_ft : c->hold_alt;
    return 0;
}

static int do_land(call *k)
{
    ac *c = k->c;
    char w[SBX_NAME_MAX + 3];
    int park = -1;
    xy to;
    if (c->t->engine != 'H')
        return no(k, TR(sweatbox_refused_not_helicopter));
    if (!airborne(c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    next_word(k->args, w, sizeof w);
    if (w[0] != '\0') {
        park = sbx_apt_find(&k->s->apt, SBX_PARKING, w[0] == '@' ? w + 1 : w, NULL);
        if (park < 0) {
            tell(k, TL(lang(k), sweatbox_refused_stand), w[0] == '@' ? w + 1 : w);
            return -1;
        }
        to = k->s->g.p[k->s->g.first[park]];
    } else {
        double v = ac_fps(c);
        to = xy_go(c->p, c->pub.hdg, v * v / 4.0 + v * 2.0);
    }
    c->dep_hdg = -1.0;
    fly_spot(k->s, c, park, to);
    return 0;
}

/* ---- the pattern, landing --------------------------------------------------------------------- */

static int make_traffic(call *k, int side)
{
    ac *c = k->c;
    rwview rv;
    int ok = 0;
    if (!airborne(c))
        ok = c->pub.st == SBX_ST_TAXI || c->pub.st == SBX_ST_HOLD_SHORT || c->pub.st == SBX_ST_FOLLOW ||
             c->pub.st == SBX_ST_POSITION || c->pub.st == SBX_ST_TAKEOFF || c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_STOPPED;
    else if (on_final(c) || (c->nav == NAV_LEG && c->leg == SBX_ST_UPWIND))
        ok = 1;
    else if (c->pub.st == SBX_ST_DEPARTING && c->nav == NAV_HEADING && ground_rolling_view(k->s, c, &rv) == 0 &&
             fabs(sbx_angle(c->pub.hdg, rv.course)) < 10.0 && fabs(rw_w(&rv, c->p)) < 1500.0) {
        /* just taken off */
        c->pub.traffic = side;
        c->dep_hdg = -1.0;
        pattern_climb_out(k->s, c);
        return 0;
    }
    if (!ok)
        return no_now(k, TR(sweatbox_refused_traffic_when));
    c->pub.traffic = side;
    c->dep_hdg = -1.0;
    return 0;
}

static int do_mlt(call *k) { return make_traffic(k, -1); }
static int do_mrt(call *k) { return make_traffic(k, 1); }

static int landing_type(call *k, int type)
{
    ac *c = k->c;
    int ok = arriving(c) || (c->pub.on_ground && c->pub.traffic != 0 && c->pub.st != SBX_ST_LANDING);
    if (c->pub.on_ground && c->pub.st == SBX_ST_LANDING && c->way == NULL) {
        rwview rv;
        ok = type == SBX_LAND_FULL_STOP || type == c->pub.landing ||
             (type != SBX_LAND_LOW_APP && ground_rolling_view(k->s, c, &rv) == 0 && rw_u(&rv, c->p) < 0.4 * rv.len);
    }
    if (!ok && c->pub.on_ground && c->pub.st == SBX_ST_LANDING)
        return no(k, TR(sweatbox_refused_landing_late));
    if (!ok)
        return no_now(k, TR(sweatbox_refused_not_arriving));
    if (c->lahso >= 0 && type != SBX_LAND_FULL_STOP)
        c->lahso = -1;
    if (c->exit_to >= 0 && type != SBX_LAND_FULL_STOP)
        ground_any_exit(c);
    if (c->pub.st == SBX_ST_STOPPED && type == SBX_LAND_FULL_STOP) { /* leaves the runway after all */
        c->pub.st = SBX_ST_LANDING;
        c->waiting_go = 0;
        c->pause_s = 5.0;
    }
    c->pub.landing = type;
    return 0;
}

static int do_fs(call *k) { return landing_type(k, SBX_LAND_FULL_STOP); }
static int do_tg(call *k) { return landing_type(k, SBX_LAND_TOUCH_GO); }
static int do_la(call *k) { return landing_type(k, SBX_LAND_LOW_APP); }

static int do_sg(call *k)
{
    char w[16];
    int secs = -1;
    next_word(k->args, w, sizeof w);
    if (w[0] != '\0' && slice_to_int(slice_cstr(w), 0, 3600, &secs) != 0)
        return no(k, TR(sweatbox_refused_sg_seconds));
    if (landing_type(k, SBX_LAND_STOP_GO) != 0)
        return -1;
    k->c->sg_s = secs;
    if (k->c->pub.st == SBX_ST_STOPPED && k->c->waiting_go && secs >= 0) {
        k->c->waiting_go = 0;
        k->c->pause_s = secs;
    }
    return 0;
}

static int do_go(call *k)
{
    ac *c = k->c;
    if (airborne(c) || c->pub.st != SBX_ST_STOPPED || c->pub.landing != SBX_LAND_STOP_GO)
        return no_now(k, TR(sweatbox_refused_not_stopped));
    c->pause_s = 0.0;
    ground_begin_roll(k->s, c);
    return 0;
}

static int do_ga(call *k)
{
    ac *c = k->c;
    int rc;
    if (!c->pub.on_ground && (rc = nav_ga(k)) != NAV_NOT)
        return rc;
    if (c->pub.on_ground)
        return c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_STOPPED || c->pub.st == SBX_ST_CLEARING
                   ? no(k, TR(sweatbox_refused_already_landed))
                   : no_now(k, TR(sweatbox_refused_not_on_final));
    if (!on_final(c) && !(c->nav == NAV_PATH && c->leg == SBX_ST_FINAL && c->pub.st == SBX_ST_BASE))
        return no_now(k, TR(sweatbox_refused_not_on_final));
    pattern_go_around(k->s, c, AROUND_TOLD);
    return 0;
}

static int do_ext(call *k)
{
    ac *c = k->c;
    if (!in_pattern(c))
        return no_now(k, TR(sweatbox_refused_not_in_pattern));
    if (c->leg != SBX_ST_UPWIND && c->leg != SBX_ST_CROSSWIND && c->leg != SBX_ST_DOWNWIND)
        return no_now(k, TR(sweatbox_refused_ext_leg));
    c->extend = 1;
    c->turn_now = 0;
    return 0;
}

static int turn_leg(call *k, int leg, text_ref not_there)
{
    ac *c = k->c;
    if (!in_pattern(c))
        return no_now(k, TR(sweatbox_refused_not_in_pattern));
    if (c->leg != leg)
        return no_now(k, not_there);
    if (leg == SBX_ST_DOWNWIND) {
        rwview rv;
        if (ground_rolling_view(k->s, c, &rv) == 0 && rw_u(&rv, c->p) > rv.thr)
            return no(k, TR(sweatbox_refused_threshold));
    }
    c->turn_now = 1;
    c->extend = 0;
    c->want_270 = 0;
    c->short_app = 0;
    c->man = MAN_NONE;
    return 0;
}

static int do_tc(call *k) { return turn_leg(k, SBX_ST_UPWIND, TR(sweatbox_refused_not_on_upwind)); }
static int do_td(call *k) { return turn_leg(k, SBX_ST_CROSSWIND, TR(sweatbox_refused_not_on_crosswind)); }
static int do_tb(call *k) { return turn_leg(k, SBX_ST_DOWNWIND, TR(sweatbox_refused_not_on_downwind)); }

static int do_msa(call *k)
{
    ac *c = k->c;
    if (!in_pattern(c))
        return no_now(k, TR(sweatbox_refused_not_in_pattern));
    if (c->leg == SBX_ST_FINAL)
        return no(k, TR(sweatbox_refused_already_on_final));
    c->short_app = 1;
    c->extend = 0;
    c->want_270 = 0;
    return 0;
}

static int do_mna(call *k)
{
    ac *c = k->c;
    if (c->nav == NAV_PATH && c->leg == SBX_ST_FINAL && c->pub.st == SBX_ST_BASE)
        return no(k, TR(sweatbox_refused_turning_in));
    if (!in_pattern(c))
        return no_now(k, TR(sweatbox_refused_not_in_pattern));
    c->short_app = 0;
    return 0;
}

static int do_ps(call *k)
{
    char w[16];
    double nm;
    next_word(k->args, w, sizeof w);
    if (word_num(w, -1e6, 1e6, &nm) != 0)
        return no(k, TR(sweatbox_refused_pattern_size));
    if (nm < 0.5)
        return no(k, TR(sweatbox_refused_pattern_small));
    if (nm > 20.0)
        return no(k, TR(sweatbox_refused_pattern_large));
    k->c->ps_nm = nm;
    if (in_pattern(k->c))
        pattern_resize(k->s, k->c);
    return 0;
}

static int full_circle(call *k, int dir)
{
    ac *c = k->c;
    if (!airborne(c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    if (c->nav == NAV_SPOT)
        return no(k, TR(sweatbox_refused_landing));
    if (c->man == MAN_360)
        return no(k, TR(sweatbox_refused_making_360));
    if (c->turn_270)
        return no(k, TR(sweatbox_refused_making_270));
    if (agl(k) < 300.0 || c->nav == NAV_LIFT)
        return no(k, TR(sweatbox_refused_low_360));
    fly_360(k->s, c, dir, 1);
    return 0;
}

static int do_ml3(call *k) { return full_circle(k, -1); }
static int do_mr3(call *k) { return full_circle(k, 1); }

static int do_m2(call *k)
{
    ac *c = k->c;
    if (!in_pattern(c))
        return no_now(k, TR(sweatbox_refused_m2_when));
    if (c->turn_270 || c->want_270)
        return no(k, TR(sweatbox_refused_m2_already));
    if (c->leg == SBX_ST_FINAL)
        return no(k, TR(sweatbox_refused_m2_final));
    c->want_270 = 1;
    c->short_app = 0;
    return 0;
}

static int do_no270(call *k)
{
    ac *c = k->c;
    if (!in_pattern(c))
        return no_now(k, TR(sweatbox_refused_m2_when));
    if (!c->want_270)
        return no(k, TR(sweatbox_refused_m2_none));
    c->want_270 = 0;
    return 0;
}

static int s_turns(call *k, int dir)
{
    ac *c = k->c;
    char w[16];
    int n = 1;
    next_word(k->args, w, sizeof w);
    if (w[0] != '\0' && slice_to_int(slice_cstr(w), 1, 20, &n) != 0)
        return NO_EXAMPLE(k, sweatbox_refused_s_turns_count);
    if (!on_final(c))
        return no_now(k, TR(sweatbox_refused_not_on_final));
    if (c->man == MAN_S)
        return no(k, TR(sweatbox_refused_s_turns_already));
    if (c->man == MAN_360)
        return no(k, TR(sweatbox_refused_making_360));
    if (c->turn_270)
        return no(k, TR(sweatbox_refused_making_270));
    if (c->turning || c->man != MAN_NONE)
        return no_now(k, TR(sweatbox_refused_not_established));
    if (pattern_s_turns(k->s, c, dir, n) != 0) {
        tell(k, TNL(lang(k), sweatbox_refused_s_turns_room, n), n);
        return -1;
    }
    return 0;
}

static int do_mls(call *k) { return s_turns(k, -1); }
static int do_mrs(call *k) { return s_turns(k, 1); }

static int do_lahso(call *k)
{
    ac *c = k->c;
    char w[16];
    int surf, end;
    const net_rwy *x;
    rwview rv;
    double t, room, need, v;
    next_word(k->args, w, sizeof w);
    if (w[0] == '\0')
        return no(k, TR(sweatbox_refused_lahso_what));
    surf = sbx_apt_find(&k->s->apt, SBX_RUNWAY, w, &end);
    if (surf < 0 || (x = net_runway(&k->s->g, surf)) == NULL) {
        tell(k, TL(lang(k), sweatbox_refused_no_runway), w);
        return -1;
    }
    if (!(arriving(c) || (c->pub.on_ground && c->pub.st == SBX_ST_LANDING && c->way == NULL)) || ground_rolling_view(k->s, c, &rv) != 0)
        return no_now(k, TR(sweatbox_refused_not_arriving));
    if (surf == c->rw_surf || !seg_cross(rv.o, rw_at(&rv, rv.len, 0.0), x->a, x->b, &t)) {
        tell(k, TL(lang(k), sweatbox_refused_lahso_no_crossing), runway_of(k), rw_name(&k->s->g, surf, end));
        return -1;
    }
    /* room to land and stop before it */
    v = c->pub.on_ground ? ac_fps(c) : c->t->final_kt * KT;
    room = t * rv.len - HOLD_RUNWAY_FT - c->t->length_ft / 2.0 - (c->pub.on_ground ? rw_u(&rv, c->p) : rv.thr + aim_ft(&rv, c->t));
    need = v * 1.5 + v * v / (2.0 * 0.85 * c->t->brake * KT);
    if (room < need) {
        tell(k, TL(lang(k), sweatbox_refused_lahso_room), fmax(room, 0.0), rw_name(&k->s->g, surf, end));
        return -1;
    }
    c->lahso = surf;
    c->pub.landing = SBX_LAND_FULL_STOP;
    return 0;
}

/* May it still be told where to leave the runway? */
static int can_leave(call *k)
{
    const ac *c = k->c;
    if (c->pub.on_ground && c->pub.st == SBX_ST_LANDING) {
        if (c->way != NULL && c->s > c->way->s_off - 60.0)
            return no(k, TR(sweatbox_refused_already_leaving));
    } else if (!to_land(c))
        return no_now(k, TR(sweatbox_refused_not_landing));
    return 0;
}

/* It chooses its way off the runway again, and taxies on from there if it was told where to. */
static void choose_again(ac *c)
{
    if (c->pub.st != SBX_ST_LANDING || c->way == NULL)
        return;
    if (c->way->req.kind == W_TAXI) {
        copy_str(c->pend, sizeof c->pend, c->way->req.path);
        c->no_stop = 1;
    }
    ground_no_way(c);
    c->pause_s = 5.0;
}

static int leave_to(call *k, int side)
{
    ac *c = k->c;
    if (can_leave(k) != 0)
        return -1;
    choose_again(c);
    c->exit_side = side;
    c->exit_to = -1;
    return 0;
}

static int do_el(call *k) { return leave_to(k, SBX_TURNOFF_LEFT); }
static int do_er(call *k) { return leave_to(k, SBX_TURNOFF_RIGHT); }

static int do_exit(call *k)
{
    ac *c = k->c;
    char w[SBX_NAME_MAX + 2], to[8];
    int surf, side = 0, stood = c->pub.st == SBX_ST_STOPPED;
    next_word(next_word(k->args, w, sizeof w), to, sizeof to);
    if (w[0] == '\0')
        return no(k, TR(sweatbox_refused_exit_what));
    if (!stood && can_leave(k) != 0)
        return -1;
    surf = sbx_apt_find(&k->s->apt, SBX_TAXIWAY, w, NULL);
    if (surf < 0) {
        tell(k, TL(lang(k), sweatbox_refused_exit_unknown), w);
        return -1;
    }
    copy_upper(to, sizeof to, to);
    if (strcmp(to, "L") == 0 || strcmp(to, "LEFT") == 0)
        side = SBX_TURNOFF_LEFT;
    else if (strcmp(to, "R") == 0 || strcmp(to, "RIGHT") == 0)
        side = SBX_TURNOFF_RIGHT;
    else if (to[0] != '\0') {
        tell(k, TL(lang(k), sweatbox_refused_exit_side), k->s->apt.s[surf].name, k->s->apt.s[surf].name);
        return -1;
    }
    if (ground_exit(k->s, c, surf, side, k->err, sizeof k->err) != 0)
        return no_because(k, k->err);
    if (!stood)
        choose_again(c);
    return 0;
}

/* ---- transponder, radio --------------------------------------------------------------------------- */

static int squawk(call *k)
{
    char w[16];
    int i, v = 0;
    next_word(k->args, w, sizeof w);
    for (i = 0; i < 4 && w[i] >= '0' && w[i] <= '7'; i++)
        v = v * 10 + (w[i] - '0');
    if (i != 4 || w[4] != '\0')
        return NO_EXAMPLE(k, sweatbox_refused_squawk);
    k->c->pub.squawk = v;
    return 0;
}

static int do_sq(call *k) { return squawk(k); }

static int do_id(call *k)
{
    k->c->pub.xpdr = SBX_XPDR_IDENT;
    k->c->ident_s = IDENT_S;
    return 0;
}

static int do_sqi(call *k) { return squawk(k) != 0 ? -1 : do_id(k); }

static int do_sn(call *k)
{
    k->c->pub.xpdr = SBX_XPDR_NORMAL;
    k->c->ident_s = 0.0;
    return 0;
}

static int do_ss(call *k)
{
    k->c->pub.xpdr = SBX_XPDR_STANDBY;
    k->c->ident_s = 0.0;
    return 0;
}

static int do_say(call *k)
{
    char w[16];
    const char *text = k->args, *rest;
    double mhz;
    uint32_t khz = 0;
    rest = next_word(k->args, w, sizeof w);
    if (strchr(w, '.') != NULL && word_num(w, 100.0, 200.0, &mhz) == 0) {
        khz = (uint32_t)floor(mhz * 1000.0 + 0.5);
        text = rest;
    }
    if (text[0] == '\0')
        return no(k, TR(sweatbox_refused_say_what));
    sim_emit(k->s, SBX_SAY_RADIO, k->id, khz, text);
    return 0;
}

/* ---- flight plan ------------------------------------------------------------------------------------- */

static int file_plan(call *k, char rules)
{
    char type[SBX_TYPE_MAX + 2], alt[16], dep[16], word[64], last[64] = "", route[SBX_ROUTE_MAX + 1];
    const char *p = next_word(k->args, type, sizeof type);
    size_t n = 0, words = 0, i;
    double ft;
    p = next_word(p, alt, sizeof alt);
    p = next_word(p, dep, sizeof dep);
    if (p[0] == '\0') {
        tell(k, TL(lang(k), sweatbox_refused_plan_parameters), k->cmd->example);
        return -1;
    }
    if (word_num(alt, 1.0, 60000.0, &ft) != 0)
        return no(k, TR(sweatbox_refused_plan_altitude));
    if (ft < 1000.0)
        ft *= 100.0; /* 220: a flight level */
    if (ft > 60000.0)
        return no(k, TR(sweatbox_refused_plan_altitude));
    route[0] = '\0';
    while (p[0] != '\0') { /* all but the last word are the route */
        p = next_word(p, word, sizeof word);
        if (last[0] != '\0') {
            size_t len = strlen(last);
            if (n + len + 2u > sizeof route)
                return too_long(k);
            if (n > 0)
                route[n++] = ' ';
            memcpy(route + n, last, len + 1u);
            n += len;
            words++;
        }
        copy_str(last, sizeof last, word);
    }
    if (words == 0)
        copy_str(route, sizeof route, "DCT");
    for (i = 0; route[i] != '\0'; i++)
        route[i] = upper(route[i]);
    if (strlen(type) > SBX_TYPE_MAX || strlen(dep) > 7u || strlen(last) > 7u)
        return no(k, TR(sweatbox_refused_plan_airports));
    sbx_sim_amend(k->s, k->id, type, dep, last, (int)ft, rules, route, NULL);
    nav_filed(k);
    return 0;
}

static int do_fp(call *k) { return file_plan(k, 'I'); }
static int do_vp(call *k) { return file_plan(k, 'V'); }

static int do_remarks(call *k)
{
    if (k->args[0] == '\0')
        return no(k, TR(sweatbox_refused_remarks_parameters));
    return sbx_sim_amend(k->s, k->id, NULL, NULL, NULL, -1, 0, NULL, k->args);
}

static int do_rename(call *k)
{
    char cs[SBX_CALLSIGN_MAX + 3];
    ac *other;
    next_word(k->args, cs, sizeof cs);
    copy_upper(cs, sizeof cs, cs);
    other = sim_find(k->s, cs);
    if (other == k->c)
        return 0;
    if (!callsign_ok(k->s, cs)) {
        if (callsign_form(cs))
            tell(k, TL(lang(k), sweatbox_refused_callsign_taken), cs);
        else
            tell(k, TL(lang(k), sweatbox_refused_callsign), cs);
        return -1;
    }
    copy_str(k->c->pub.callsign, sizeof k->c->pub.callsign, cs);
    return 0;
}

/* ---- the simulation ------------------------------------------------------------------------------------- */

static int do_p(call *k)
{
    k->s->st.paused = 1;
    tell(k, "%s", TL(lang(k), sweatbox_answer_paused));
    return 0;
}

static int do_un(call *k)
{
    if (k->s->st.ms >= MS_MAX)
        return no(k, TR(sweatbox_refused_too_old));
    k->s->st.paused = 0;
    tell(k, "%s", TL(lang(k), sweatbox_answer_unpaused));
    return 0;
}

static int do_del(call *k)
{
    k->c->dead = 1;
    return 0;
}

static int do_delall(call *k)
{
    size_t n = k->s->st.n + k->s->st.nw;
    sbx_sim_delete_all(k->s);
    tell(k, TNL(lang(k), sweatbox_answer_deleted, n), (unsigned)n);
    return 0;
}

static int seconds(call *k, int max, int *out, const char **rest)
{
    char w[16];
    *rest = next_word(k->args, w, sizeof w);
    if (slice_to_int(slice_cstr(w), 1, max, out) != 0) {
        tell(k, TL(lang(k), sweatbox_refused_seconds), max);
        return -1;
    }
    return 0;
}

static int cannot_wait(call *k, const sbx_cmd *cmd)
{
    tell(k, TL(lang(k), sweatbox_refused_cannot_wait), cmd->name);
    return -1;
}

/* What will be asked then has to make sense now. */
int obey_for_later(call *k, const char *line, const sbx_cmd **out)
{
    const char *p;
    char w[24];
    int inner;
    const sbx_cmd *cmd;
    (void)next_word(line, w, sizeof w);
    cmd = sbx_cmd_read(line, k->c != NULL, &p);
    while (cmd != NULL && (strcmp(cmd->name, "in") == 0 || strcmp(cmd->name, "at") == 0)) {
        if (strcmp(cmd->name, "at") == 0)
            p = sbx_cmd_behind_when(p);
        else {
            p = next_word(p, w, sizeof w);
            if (slice_to_int(slice_cstr(w), 1, IN_MAX_S, &inner) != 0) {
                tell(k, TL(lang(k), sweatbox_refused_seconds), IN_MAX_S);
                return -1;
            }
        }
        (void)next_word(p, w, sizeof w);
        cmd = sbx_cmd_read(p, k->c != NULL, &p);
    }
    if (w[0] == '\0')
        return strcmp(k->cmd->name, "in") == 0 ? no(k, TR(sweatbox_refused_in_which)) : no(k, TR(sweatbox_refused_at_which));
    if (cmd == NULL) {
        tell(k, TL(lang(k), sweatbox_refused_command), w);
        return -1;
    }
    if ((cmd->flags & (SBX_C_DESK | SBX_C_LISTS)) || strcmp(cmd->name, "back") == 0 || strcmp(cmd->name, "skip") == 0)
        return cannot_wait(k, cmd);
    if ((cmd->flags & SBX_C_AIRCRAFT) && k->c == NULL) {
        tell(k, TL(lang(k), sweatbox_refused_needs_aircraft), cmd->name);
        return -1;
    }
    *out = cmd;
    return 0;
}

static int do_in(call *k)
{
    const char *rest;
    int secs;
    const sbx_cmd *cmd;
    uint32_t id;
    if (seconds(k, IN_MAX_S, &secs, &rest) != 0 || obey_for_later(k, rest, &cmd) != 0)
        return -1;
    id = (cmd->flags & SBX_C_AIRCRAFT) ? k->id : 0;
    if (sim_later(k->s, id, k->s->st.ms + (uint32_t)secs * 1000u, rest, 0) != 0)
        return no(k, TR(sweatbox_refused_too_many_wait));
    return 0;
}

static int do_back(call *k)
{
    const char *rest;
    int secs, got;
    if (seconds(k, SBX_REWIND_S, &secs, &rest) != 0)
        return -1;
    if (k->s->queued)
        return cannot_wait(k, k->cmd);
    got = sbx_sim_rewind(k->s, secs);
    k->c = NULL;
    if (got < 0)
        return no(k, TR(sweatbox_refused_nothing_before));
    tell(k, TNL(lang(k), sweatbox_answer_went_back, got), got);
    return 0;
}

static int do_skip(call *k)
{
    const char *rest;
    int secs, i;
    size_t j;
    if (seconds(k, SKIP_MAX_S, &secs, &rest) != 0)
        return -1;
    if (k->s->queued)
        return cannot_wait(k, k->cmd);
    if ((uint32_t)secs * 1000u > MS_MAX - k->s->st.ms)
        return no(k, TR(sweatbox_refused_too_old));
    k->s->depth--;
    for (i = 0; i < secs * 1000 / (int)SBX_STEP_MS; i++)
        sim_advance(k->s, NULL, NULL, 1);
    k->s->depth++;
    k->c = NULL;
    for (j = 0; j < k->s->st.n; j++)
        k->s->st.a[j].pub.jumps++;
    tell(k, TNL(lang(k), sweatbox_answer_went_on, secs), secs);
    return 0;
}

static int on_off(call *k, int *v)
{
    char w[8];
    next_word(k->args, w, sizeof w);
    copy_upper(w, sizeof w, w);
    if (strcmp(w, "ON") == 0)
        *v = 1;
    else if (strcmp(w, "OFF") == 0)
        *v = 0;
    else if (w[0] != '\0') {
        tell(k, TL(lang(k), sweatbox_refused_on_or_off), k->cmd->name, k->cmd->name);
        return -1;
    }
    if (*v)
        tell(k, TL(lang(k), sweatbox_answer_is_on), k->cmd->name);
    else
        tell(k, TL(lang(k), sweatbox_answer_is_off), k->cmd->name);
    return 0;
}

static int do_spacing(call *k) { return on_off(k, &k->s->st.spacing); }
static int do_autodel(call *k) { return on_off(k, &k->s->st.delete_parked); }
static int do_reports(call *k) { return on_off(k, &k->s->st.reports); }

static int do_ops(call *k)
{
    const state *st = &k->s->st;
    unsigned a = st->arrivals, d = st->departures;
    double min = st->ms / 60000.0;
    if (st->ms < 1000u)
        return no(k, TR(sweatbox_refused_no_time));
    if (a + d == 0)
        return no(k, TR(sweatbox_refused_no_operations));
    tell(k, TL(lang(k), sweatbox_answer_ops),
         min, a, d, a + d, a / min, d / min, (a + d) / min);
    return 0;
}

static int do_seed(call *k)
{
    char w[24];
    uint64_t v;
    next_word(k->args, w, sizeof w);
    if (slice_to_u64(slice_cstr(w), 10, &v) != 0)
        return no(k, TR(sweatbox_refused_seed_which));
    k->s->st.rng = v;
    return 0;
}

/* ---- debugging --------------------------------------------------------------------------------------------- */

static int do_fhn(call *k)
{
    ac *c = k->c;
    double hdg;
    char w[16];
    if (!airborne(c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    next_word(k->args, w, sizeof w);
    if (heading(k, w, &hdg) != 0)
        return NO_EXAMPLE(k, sweatbox_refused_heading);
    break_off(k);
    c->dep_hdg = -1.0;
    c->pub.hdg = c->pub.track = hdg;
    c->pub.bank = c->pub.turn_dps = 0.0;
    c->pub.jumps++;
    fly_heading(c, hdg, 0);
    c->told_hdg = 1;
    return 0;
}

static int do_sln(call *k)
{
    ac *c = k->c;
    if (!airborne(c))
        return no_now(k, TR(sweatbox_refused_not_airborne));
    if (do_spd(k) != 0)
        return -1;
    c->pub.gs_kt = c->hold_kt;
    c->pub.jumps++;
    return 0;
}

static int do_getcoords(call *k)
{
    const sbx_ac *p = &k->c->pub;
    tell(k, TL(lang(k), sweatbox_answer_coordinates), p->pos.lat, p->pos.lon, p->alt_ft, to_mag(k->s, p->hdg), p->gs_kt);
    return 0;
}

static int do_moveto(call *k)
{
    ac *c = k->c;
    char a[32], b[32];
    xy to;
    next_word(next_word(k->args, a, sizeof a), b, sizeof b);
    if (b[0] == '\0')
        return no(k, TR(sweatbox_refused_coordinates));
    if (place(k, &to) != 0)
        return -1;
    c->pub.jumps++;
    c->p = to;
    c->pub.pos = sbx_from_xy(&k->s->g.pl, to);
    if (c->pub.on_ground) {
        ground_no_way(c);
        c->pub.gs_kt = 0.0;
        c->pub.cleared_takeoff = 0;
        c->line_up = c->stop = c->no_stop = 0;
        c->pend[0] = '\0';
        c->rw_surf = c->rw_end = c->lahso = -1;
        ground_any_exit(c);
        c->at_park = sim_surface_at(k->s, to, 60.0, SBX_PARKING);
        c->surf = c->at_park >= 0 ? -1 : sim_surface_at(k->s, to, 150.0, 0);
        if (c->surf >= 0 && k->s->apt.s[c->surf].kind == SBX_PARKING)
            c->surf = -1;
        c->pub.st = c->at_park >= 0 ? SBX_ST_PARKED : SBX_ST_HOLD;
    } else {
        break_off(k);
        fly_free(c);
        c->pub.st = SBX_ST_FLYING;
    }
    return 0;
}

static int do_appmode(call *k)
{
    tell(k, "%s", TL(lang(k), sweatbox_answer_appmode));
    return 0;
}

static int do_setairline(call *k)
{
    char w[8];
    size_t i;
    next_word(k->args, w, sizeof w);
    copy_upper(w, sizeof w, w);
    for (i = 0; w[i] != '\0'; i++)
        if (!((w[i] >= 'A' && w[i] <= 'Z')) || i >= 3u)
            return no(k, TR(sweatbox_refused_airline));
    if (i != 0 && i != 3u)
        return no(k, TR(sweatbox_refused_airline));
    copy_str(k->s->st.airline, sizeof k->s->st.airline, w);
    if (i == 0)
        tell(k, "%s", TL(lang(k), sweatbox_answer_airlines_again));
    return 0;
}

/* ---- adding ---------------------------------------------------------------------------------------------------- */

static int do_add(call *k)
{
    char text[600] = "";
    int rc = gen_add(k->s, k->args, text, sizeof text);
    k->c = NULL; /* the others have moved in memory */
    if (text[0] != '\0')
        tell(k, "%s", text);
    return rc;
}

static int do_arrivals(call *k)
{
    int rc = gen_arrivals(k->s, k->args, k->out, k->ctx);
    k->c = NULL;
    return rc;
}

static int do_departures(call *k)
{
    int rc = gen_departures(k->s, k->args, k->out, k->ctx);
    k->c = NULL;
    return rc;
}

/* ---- all of them ------------------------------------------------------------------------------------------------- */

static const struct {
    const char *name;
    int (*fn)(call *k);
} todo[] = {
    {"add", do_add},         {"arrivals", do_arrivals}, {"departures", do_departures},
    {"push", do_push}, {"taxi", do_taxi},       {"hold", do_hold},         {"res", do_res},
    {"cross", do_cross},     {"nostop", do_nostop},     {"pass", do_pass},
    {"pos", do_pos},         {"hs", do_hs},             {"cto", do_cto},
    {"ctomlt", do_ctomlt},   {"ctomrt", do_ctomrt},     {"ctopp", do_ctopp},
    {"ctoc", do_ctoc},       {"fh", do_fh},             {"tl", do_tl},
    {"tr", do_tr},           {"fph", do_fph},           {"cm", do_cm},
    {"spd", do_spd},         {"dct", do_dct},           {"app", do_app},
    {"orbit", do_orbit},     {"land", do_land},         {"elc", do_elc},
    {"eld", do_eld},         {"elb", do_elb},           {"erc", do_erc},
    {"erd", do_erd},         {"erb", do_erb},           {"ef", do_ef},
    {"mlt", do_mlt},         {"mrt", do_mrt},           {"fs", do_fs},
    {"tg", do_tg},           {"sg", do_sg},             {"la", do_la},
    {"go", do_go},           {"ga", do_ga},             {"ext", do_ext},
    {"tc", do_tc},           {"td", do_td},             {"tb", do_tb},
    {"msa", do_msa},         {"mna", do_mna},           {"ps", do_ps},
    {"ml3", do_ml3},         {"mr3", do_mr3},           {"m2", do_m2},
    {"no270", do_no270},     {"mls", do_mls},           {"mrs", do_mrs},
    {"lahso", do_lahso},     {"el", do_el},             {"er", do_er},
    {"exit", do_exit},       {"tspd", do_tspd},         {"taxispeed", do_taxispeed},
    {"sq", do_sq},           {"sqi", do_sqi},           {"id", do_id},
    {"sn", do_sn},           {"ss", do_ss},             {"say", do_say},
    {"fp", do_fp},           {"vp", do_vp},             {"remarks", do_remarks},
    {"rename", do_rename},   {"p", do_p},               {"un", do_un},
    {"del", do_del},         {"delall", do_delall},     {"in", do_in},
    {"back", do_back},       {"skip", do_skip},         {"spacing", do_spacing},
    {"autodel", do_autodel}, {"reports", do_reports},   {"ops", do_ops},
    {"seed", do_seed},       {"fhn", do_fhn},           {"sln", do_sln},
    {"getcoords", do_getcoords}, {"moveto", do_moveto}, {"appmode", do_appmode},
    {"setairline", do_setairline},
};

/* It has looked at more of the navigation data than a command may: the aircraft is as it was before, and that is the answer. */
static int too_much(call *k, const ac *was)
{
    ac *c = k->id != 0 ? sim_get(k->s, k->id) : NULL;
    if (c != NULL && was->pub.id != 0) {
        way *w = c->way;
        fplan *p = c->plan;
        *c = *was;
        way_drop(w);
        fplan_drop(p);
    } else {
        way_drop(was->way);
        fplan_drop(was->plan);
    }
    k->s->looks = 0;
    tell(k, "%s", TL(lang(k), sweatbox_fms_too_much));
    return -1;
}

int sbx_sim_command(sbx_sim *s, uint32_t id, const char *line, sbx_out_fn out, void *ctx)
{
    call k;
    ac was;
    char word[24], args[SBX_LINE_MAX + 1], clean[2u * SBX_LINE_MAX];
    const char *p;
    size_t i, n;
    int rc = -1, surf = -1, end = -1;
    memset(&k, 0, sizeof k);
    k.s = s;
    k.id = id;
    k.out = out;
    k.ctx = ctx;
    copy_text(clean, sizeof clean, line);
    (void)next_word(clean, word, sizeof word);
    k.cmd = sbx_cmd_read(clean, id != 0, &p);
    n = strlen(p);
    while (n > 0 && blank(p[n - 1u]))
        n--;
    if (n > SBX_LINE_MAX)
        return too_long(&k);
    memcpy(args, p, n);
    args[n] = '\0';
    k.args = args;
    if (k.cmd == NULL) {
        tell(&k, TL(lang(&k), sweatbox_refused_command), word);
        return -1;
    }
    if (k.cmd->flags & SBX_C_DESK) {
        tell(&k, TL(lang(&k), sweatbox_refused_not_simulation), k.cmd->name);
        return -1;
    }
    if (s->queued && (k.cmd->flags & SBX_C_LISTS)) /* from a scenario or a saved session */
        return cannot_wait(&k, k.cmd);
    if ((k.cmd->flags & SBX_C_LISTS) && sim_nav_shut(s))
        return no(&k, TR(sweatbox_navcmd_private));
    k.c = id != 0 ? sim_get(s, id) : NULL;
    if ((k.cmd->flags & SBX_C_AIRCRAFT) && k.c == NULL) {
        tell(&k, TL(lang(&k), sweatbox_refused_needs_aircraft), k.cmd->name);
        return -1;
    }
    if (!s->have_apt && (k.cmd->group == SBX_G_ADD || k.c != NULL))
        return no(&k, TR(sweatbox_refused_no_airport));
    if (s->depth == 0 && !s->queued && k.c != NULL) {
        if (sim_first_lines(s, id) != 0)
            return no(&k, TR(sweatbox_refused_first_commands));
        k.c = sim_get(s, id);
        if (k.c == NULL)
            return no(&k, TR(sweatbox_refused_gone));
    }
    memset(&was, 0, sizeof was);
    if (s->depth == 0) {
        s->work = WAY_WORK_MAX;
        s->looks = NAV_WORK_MAX;
        if (k.c != NULL) {
            was = *k.c;
            way_keep(was.way);
            fplan_keep(was.plan);
        }
    }
    if (k.c != NULL) {
        surf = k.c->rw_surf;
        end = k.c->rw_end;
    }
    s->depth++;
    for (i = nav_obey(&k, &rc) ? sizeof todo / sizeof todo[0] : 0; i < sizeof todo / sizeof todo[0]; i++)
        if (strcmp(todo[i].name, k.cmd->name) == 0) {
            rc = todo[i].fn(&k);
            break;
        }
    if (rc == 0)
        nav_took(&k);
    s->depth--;
    if (s->depth == 0) {
        ac *c;
        if (s->looks < 0)
            rc = too_much(&k, &was);
        else {
            way_drop(was.way);
            fplan_drop(was.plan);
        }
        c = id != 0 ? sim_get(s, id) : NULL;
        if (c != NULL) { /* the answer already says what it does now */
            if (rc == 0)
                ground_told(s, c);
            if (ground_forgets_taxi(c, surf, end))
                tell(&k, "%s", TL(lang(&k), sweatbox_answer_taxi_forgotten));
            ac_refresh(s, c);
        }
        sim_remove_dead(s);
    }
    return rc;
}
