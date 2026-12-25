/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The commands (cmd.h has the table): what each one asks of the aircraft, and
 * when it cannot be done. The sentences are TWRTrainer's where it has one. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "sweatbox/internal.h"

#define IDENT_S 20.0
#define SKIP_MAX_S 1800

typedef struct {
    sbx_sim *s;
    uint32_t id;
    ac *c;                /* NULL for commands that need none */
    const sbx_cmd *cmd;
    const char *args;     /* without blanks around it */
    sbx_out_fn out;
    void *ctx;
    char err[200];
} call;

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
    char text[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    sbxt_mend(text, sizeof text);
    if (k->out != NULL)
        k->out(k->ctx, text);
}

static int no(call *k, const char *text)
{
    tell(k, "%s", text);
    return -1;
}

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

/* ---- on the ground ------------------------------------------------------------------ */

static int do_taxi(call *k)
{
    ac *c = k->c;
    char note[160] = "";
    if (airborne(c) || c->pub.st == SBX_ST_TAKEOFF)
        return no(k, "Not taxiing, parked, holding short, holding in position, or landed.");
    if (rolling(c) && c->pub.landing != SBX_LAND_FULL_STOP)
        return no(k, "Not making a full stop. Use \"fs\" first.");
    if (strlen(k->args) > SBX_LINE_MAX)
        return no(k, "Too long.");
    if (ground_taxi(k->s, c, k->args, k->err, sizeof k->err, note, sizeof note) != 0)
        return no(k, k->err);
    if (c->pub.st == SBX_ST_STOPPED || c->pub.st == SBX_ST_CLEAR)
        c->pub.st = SBX_ST_TAXI;
    c->waiting_go = 0;
    c->lahso = c->pub.st == SBX_ST_LANDING ? c->lahso : -1;
    if (note[0] != '\0')
        tell(k, "%s", note);
    return 0;
}

static int do_hold(call *k)
{
    ac *c = k->c;
    if (airborne(c) || c->way == NULL || c->stop || at_hold(c) >= 0 || c->pub.st == SBX_ST_LANDING)
        return no(k, "Not taxiing.");
    c->stop = 1;
    return 0;
}

static int do_res(call *k)
{
    ac *c = k->c;
    int h = airborne(c) ? -1 : at_hold(c);
    if (airborne(c))
        return no(k, "Not holding.");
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
            return no(k, "Can't resume taxi while holding short of departure runway, use the \"pos\" command.");
        c->held &= ~(1u << h);
        return 0;
    }
    if (c->pub.st == SBX_ST_FOLLOW) {
        const ac *o = sim_get(k->s, c->behind);
        tell(k, "Waiting behind %s, goes on by itself. Use \"pass\" to taxi past.", o != NULL ? o->pub.callsign : "traffic");
        return -1;
    }
    return no(k, "Not holding.");
}

static int do_cross(call *k)
{
    ac *c = k->c;
    char w[SBX_NAME_MAX + 2];
    int surf, i, dep = 0;
    next_word(k->args, w, sizeof w);
    if (w[0] == '\0')
        return no(k, "Cross what?");
    surf = sbx_apt_find(&k->s->apt, SBX_RUNWAY, w, NULL);
    if (surf < 0)
        surf = sbx_apt_find(&k->s->apt, SBX_TAXIWAY, w, NULL);
    if (surf < 0)
        surf = sbx_apt_find(&k->s->apt, SBX_HOLD, w, NULL);
    if (surf < 0)
        return no(k, "Runway/taxiway not found in airport file.");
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
        return no(k, "Can't resume taxi while holding short of departure runway, use the \"pos\" command.");
    return no(k, "Not holding short of that runway/taxiway, and not planning to.");
}

static int do_nostop(call *k)
{
    ac *c = k->c;
    if (!(on_final(c) || (c->pub.on_ground && (c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_CLEARING))))
        return no(k, "Not landed or on final.");
    c->no_stop = 1;
    return 0;
}

static int do_pass(call *k)
{
    ac *c = k->c;
    if (airborne(c) || c->way == NULL)
        return no(k, "Not taxiing.");
    if (c->behind == 0)
        return no(k, "Nobody is in the way.");
    memmove(c->pass + 1, c->pass, sizeof c->pass - sizeof c->pass[0]);
    c->pass[0] = c->behind;
    c->behind = 0;
    c->gap_s = -1.0;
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

static int do_pos(call *k)
{
    ac *c = k->c;
    int h;
    if (airborne(c) || !(c->pub.st == SBX_ST_TAXI || c->pub.st == SBX_ST_HOLD_SHORT || c->pub.st == SBX_ST_FOLLOW ||
                         c->pub.st == SBX_ST_POSITION))
        return no(k, "Not taxiing or holding short.");
    if (c->pub.st == SBX_ST_POSITION) {
        if (!c->pub.cleared_takeoff)
            return no(k, "Not taxiing or holding short.");
        c->pub.cleared_takeoff = 0;
        c->line_up = 1;
        return 0;
    }
    if (c->way == NULL || c->way->dep_surf < 0)
        return no(k, "Not on the way to a runway for departure.");
    h = next_hold(c);
    if (h >= 0 && !(c->way->hold[h].flags & H_DEPARTURE))
        return no(k, "Not holding short of or approaching departure runway.");
    c->line_up = 1;
    c->pub.cleared_takeoff = 0;
    return 0;
}

static int do_hs(call *k)
{
    ac *c = k->c;
    unsigned i;
    if (airborne(c) || !(c->line_up || c->pub.cleared_takeoff) || c->pub.st == SBX_ST_TAKEOFF)
        return no(k, "Not commanded to position and hold or cleared for takeoff.");
    if (past_line(c))
        return no(k, "Already past the hold line. Use \"ctoc\" or \"taxi\".");
    for (i = 0; i < c->way->nhold; i++)
        if ((c->way->hold[i].flags & H_DEPARTURE) && c->way->hold[i].s - c->s < stop_ft(ac_fps(c), 5.0))
            return no(k, "Too late to hold short.");
    c->line_up = 0;
    c->pub.cleared_takeoff = 0;
    return 0;
}

static int clear_takeoff(call *k, int side)
{
    ac *c = k->c;
    char w[16];
    double hdg = -1.0;
    if (airborne(c) || !(c->pub.st == SBX_ST_TAXI || c->pub.st == SBX_ST_HOLD_SHORT || c->pub.st == SBX_ST_FOLLOW ||
                         c->pub.st == SBX_ST_POSITION))
        return no(k, "Not taxiing, holding short or in position.");
    if (c->rw_surf < 0 || (c->way != NULL && c->way->dep_surf < 0) || (c->way == NULL && c->pub.st != SBX_ST_POSITION))
        return no(k, "No departure runway assigned.");
    if (side == 0) {
        next_word(k->args, w, sizeof w);
        if (w[0] != '\0' && heading(k, w, &hdg) != 0)
            tell(k, "Invalid heading, using runway heading.");
    }
    c->pub.cleared_takeoff = 1;
    c->pub.traffic = side;
    c->dep_hdg = hdg;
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
        return no(k, "Not a helo.");
    if (airborne(c) || c->pub.st == SBX_ST_TAKEOFF || c->pub.st == SBX_ST_LANDING || ac_fps(c) > 40.0)
        return no(k, "Not taxiing, parked or holding short.");
    next_word(k->args, w, sizeof w);
    if (w[0] != '\0' && heading(k, w, &hdg) != 0) {
        tell(k, "Invalid heading, using due north.");
        hdg = to_true(k->s, 360.0);
    }
    fly_lift(k->s, c, hdg);
    return 0;
}

static int do_ctoc(call *k)
{
    ac *c = k->c;
    if (airborne(c) || !(c->pub.cleared_takeoff || c->pub.st == SBX_ST_TAKEOFF))
        return no(k, "Not cleared for takeoff.");
    if (c->pub.st == SBX_ST_TAKEOFF) {
        if (c->abort)
            return no(k, "Not cleared for takeoff.");
        if (c->pub.gs_kt > 0.85 * c->t->rotate_kt)
            return no(k, "Too fast to stop.");
        c->abort = 1;
    }
    c->pub.cleared_takeoff = 0;
    if (!past_line(c))
        c->line_up = 0;
    return 0;
}

/* ---- in the air --------------------------------------------------------------------------- */

static int turn(call *k, int dir)
{
    ac *c = k->c;
    char w[16];
    double hdg;
    int before = c->pub.on_ground && (c->pub.st == SBX_ST_TAKEOFF);
    if (c->pub.on_ground && !before)
        return no(k, "Not airborne or taking off.");
    next_word(k->args, w, sizeof w);
    if (heading(k, w, &hdg) != 0)
        return no(k, "Invalid heading.");
    if (before) {
        c->dep_hdg = hdg;
        c->pub.traffic = 0;
        return 0;
    }
    if (c->nav == NAV_LIFT) {
        c->want = hdg;
        return 0;
    }
    if (c->pub.st == SBX_ST_DEPARTING && agl(k) < 400.0) {
        c->dep_hdg = hdg; /* turns once it is high enough */
        return 0;
    }
    break_off(k);
    c->dep_hdg = -1.0;
    fly_heading(c, hdg, dir);
    return 0;
}

static int do_fh(call *k) { return turn(k, 0); }
static int do_tl(call *k) { return turn(k, -1); }
static int do_tr(call *k) { return turn(k, 1); }

static int do_fph(call *k)
{
    ac *c = k->c;
    if (!airborne(c))
        return no(k, "Not airborne.");
    break_off(k);
    c->dep_hdg = -1.0;
    if (c->nav != NAV_LIFT)
        /* where the nose is once the wings are level */
        fly_heading(c, sbx_norm360(c->pub.hdg + c->pub.turn_dps * fabs(c->pub.bank) / roll_rate(c) * 0.5), 0);
    return 0;
}

static int do_cm(call *k)
{
    ac *c = k->c;
    char w[16];
    double alt;
    int up;
    if (c->pub.on_ground && c->pub.st != SBX_ST_TAKEOFF)
        return no(k, "Not airborne or taking off.");
    next_word(k->args, w, sizeof w);
    if (word_num(w, -2000.0, 60000.0, &alt) != 0)
        return no(k, "Invalid altitude.");
    if (alt < sim_field(k->s))
        return no(k, "Specified altitude is below field elevation.");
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
        tell(k, "Leaves the final, heading %03.0f.", to_mag(k->s, hdg));
    }
    if (c->nav == NAV_SPOT)
        return no(k, "Landing.");
    c->hold_alt = alt;
    return 0;
}

static int do_spd(call *k)
{
    ac *c = k->c;
    char w[16];
    double kt, can;
    if (c->pub.on_ground && c->pub.st != SBX_ST_TAKEOFF)
        return no(k, "Not airborne or taking off.");
    next_word(k->args, w, sizeof w);
    if (word_num(w, 0.0, 2000.0, &kt) != 0)
        return no(k, "Invalid speed.");
    can = clampd(kt, fmax(c->t->min_kt, 1.0), sbx_type_max_kt(c->t, c->pub.alt_ft));
    if (fabs(can - kt) > 1.0)
        tell(k, "Unable %.0f knots, flying %.0f.", kt, can);
    c->hold_kt = can;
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
        if (i < 0)
            return no(k, "Unknown parking space.");
        *out = k->s->g.p[k->s->g.first[i]];
        return 0;
    }
    if (b[0] != '\0') {
        sbx_pt q;
        size_t n = strlen(a);
        if (n > 0 && a[n - 1u] == ',')
            a[n - 1u] = '\0';
        if (word_num(a, -89.0, 89.0, &lat) != 0 || word_num(b, -180.0, 180.0, &lon) != 0)
            return no(k, "Invalid coordinates.");
        q.lat = lat;
        q.lon = lon;
        *out = sbx_to_xy(&k->s->g.pl, q);
        if (fabs(out->x) > FAR_FT || fabs(out->y) > FAR_FT)
            return no(k, "Too far away.");
        return 0;
    }
    if (rw_find(&k->s->g, a, &rv) != 0)
        return no(k, "Invalid runway.");
    *out = rw_at(&rv, rv.thr, 0.0);
    return 0;
}

static int do_dct(call *k)
{
    xy to;
    if (!airborne(k->c))
        return no(k, "Not airborne.");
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
    if (w[0] == '\0' || rw_find(&k->s->g, w, rv) != 0)
        return no(k, "Invalid runway.");
    return 0;
}

static int enter(call *k, int side, int leg)
{
    rwview rv;
    ac *c = k->c;
    if (!airborne(c))
        return no(k, "Not airborne.");
    if (find_runway(k, &rv) != 0)
        return -1;
    c->dep_hdg = -1.0;
    c->lahso = -1;
    if (pattern_enter(k->s, c, &rv, side != 0 ? side : c->pub.traffic, leg) != 0)
        return no(k, "Unable.");
    return 0;
}

static int do_elc(call *k) { return enter(k, -1, SBX_ST_CROSSWIND); }
static int do_eld(call *k) { return enter(k, -1, SBX_ST_DOWNWIND); }
static int do_elb(call *k) { return enter(k, -1, SBX_ST_BASE); }
static int do_erc(call *k) { return enter(k, 1, SBX_ST_CROSSWIND); }
static int do_erd(call *k) { return enter(k, 1, SBX_ST_DOWNWIND); }
static int do_erb(call *k) { return enter(k, 1, SBX_ST_BASE); }
static int do_ef(call *k) { return enter(k, 0, SBX_ST_FINAL); }

static int do_app(call *k)
{
    rwview rv;
    ac *c = k->c;
    int rc;
    if (!airborne(c))
        return no(k, "Not airborne.");
    if (find_runway(k, &rv) != 0)
        return -1;
    c->dep_hdg = -1.0;
    c->lahso = -1;
    rc = pattern_app(k->s, c, &rv);
    if (rc < 0)
        return no(k, "Unable.");
    if (rc > 0)
        tell(k, "This heading does not lead to the final. Turning to it now.");
    return 0;
}

static int do_orbit(call *k)
{
    ac *c = k->c;
    char w[16];
    int dir;
    next_word(k->args, w, sizeof w);
    dir = upper(w[0]) == 'L' ? -1 : upper(w[0]) == 'R' ? 1 : 0;
    if (!airborne(c))
        return no(k, "Not airborne.");
    if (dir == 0)
        return no(k, "Left or right? Example: \"orbit l\"");
    if (agl(k) < 300.0 || c->nav == NAV_LIFT || c->nav == NAV_SPOT)
        return no(k, "Too low to circle.");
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
        return no(k, "Not a helo.");
    if (!airborne(c))
        return no(k, "Not airborne.");
    next_word(k->args, w, sizeof w);
    if (w[0] != '\0') {
        park = sbx_apt_find(&k->s->apt, SBX_PARKING, w[0] == '@' ? w + 1 : w, NULL);
        if (park < 0)
            return no(k, "Unknown parking space.");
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
        return no(k, "Not taxiing, holding short, in position, taking off or on final.");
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
    if (!ok)
        return no(k, "Not in pattern or arriving.");
    if (c->lahso >= 0 && type != SBX_LAND_FULL_STOP)
        c->lahso = -1;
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
        return no(k, "Invalid number of seconds.");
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
        return no(k, "Not stopping on runway.");
    c->pause_s = 0.0;
    ground_begin_roll(k->s, c);
    return 0;
}

static int do_ga(call *k)
{
    ac *c = k->c;
    if (c->pub.on_ground)
        return no(k, c->pub.st == SBX_ST_LANDING || c->pub.st == SBX_ST_STOPPED || c->pub.st == SBX_ST_CLEARING ? "Already landed."
                                                                                                           : "Not on final.");
    if (!on_final(c) && !(c->nav == NAV_PATH && c->leg == SBX_ST_FINAL && c->pub.st == SBX_ST_BASE))
        return no(k, "Not on final.");
    pattern_go_around(k->s, c, NULL);
    return 0;
}

static int do_ext(call *k)
{
    ac *c = k->c;
    if (!in_pattern(c))
        return no(k, "Not in pattern.");
    if (c->leg != SBX_ST_UPWIND && c->leg != SBX_ST_CROSSWIND && c->leg != SBX_ST_DOWNWIND)
        return no(k, "Can only extend upwind, crosswind or downwind leg.");
    c->extend = 1;
    c->turn_now = 0;
    return 0;
}

static int turn_leg(call *k, int leg, const char *not_there)
{
    ac *c = k->c;
    if (!in_pattern(c))
        return no(k, "Not in pattern.");
    if (c->leg != leg)
        return no(k, not_there);
    if (leg == SBX_ST_DOWNWIND) {
        rwview rv;
        if (ground_rolling_view(k->s, c, &rv) == 0 && rw_u(&rv, c->p) > rv.thr)
            return no(k, "Haven't passed threshold yet.");
    }
    c->turn_now = 1;
    c->extend = 0;
    c->want_270 = 0;
    c->short_app = 0;
    c->man = MAN_NONE;
    return 0;
}

static int do_tc(call *k) { return turn_leg(k, SBX_ST_UPWIND, "Not on upwind leg of pattern."); }
static int do_td(call *k) { return turn_leg(k, SBX_ST_CROSSWIND, "Not on crosswind leg of pattern."); }
static int do_tb(call *k) { return turn_leg(k, SBX_ST_DOWNWIND, "Not on downwind leg of pattern."); }

static int do_msa(call *k)
{
    ac *c = k->c;
    if (!in_pattern(c))
        return no(k, "Not in pattern.");
    if (c->leg == SBX_ST_FINAL)
        return no(k, "Already on final.");
    c->short_app = 1;
    c->extend = 0;
    c->want_270 = 0;
    return 0;
}

static int do_mna(call *k)
{
    ac *c = k->c;
    if (c->nav == NAV_PATH && c->leg == SBX_ST_FINAL && c->pub.st == SBX_ST_BASE)
        return no(k, "Already turning in.");
    if (!in_pattern(c))
        return no(k, "Not in pattern.");
    c->short_app = 0;
    return 0;
}

static int do_ps(call *k)
{
    char w[16];
    double nm;
    next_word(k->args, w, sizeof w);
    if (word_num(w, -1e6, 1e6, &nm) != 0)
        return no(k, "Invalid pattern size.");
    if (nm < 0.5)
        return no(k, "Minimum pattern size is 0.5 nautical miles.");
    if (nm > 20.0)
        return no(k, "Maximum pattern size is 20 nautical miles.");
    k->c->ps_nm = nm;
    if (in_pattern(k->c))
        pattern_resize(k->s, k->c);
    return 0;
}

static int full_circle(call *k, int dir)
{
    ac *c = k->c;
    if (!airborne(c) || c->nav == NAV_LIFT || c->nav == NAV_SPOT)
        return no(k, "Not airborne.");
    if (c->man == MAN_360)
        return no(k, "Already making a 360.");
    if (c->turn_270)
        return no(k, "Already making a 270.");
    if (agl(k) < 300.0)
        return no(k, "Too low for a 360.");
    fly_360(k->s, c, dir, 1);
    return 0;
}

static int do_ml3(call *k) { return full_circle(k, -1); }
static int do_mr3(call *k) { return full_circle(k, 1); }

static int do_m2(call *k)
{
    ac *c = k->c;
    if (!in_pattern(c))
        return no(k, "Not in the pattern.");
    if (c->turn_270 || c->want_270)
        return no(k, "Already making a 270 to the next leg.");
    if (c->leg == SBX_ST_FINAL)
        return no(k, "Not set up to make a 270 to the next leg.");
    c->want_270 = 1;
    c->short_app = 0;
    return 0;
}

static int do_no270(call *k)
{
    ac *c = k->c;
    if (!in_pattern(c))
        return no(k, "Not in the pattern.");
    if (!c->want_270)
        return no(k, "Not set up to make a 270 to the next leg.");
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
        return no(k, "Invalid number of s-turns.");
    if (!on_final(c))
        return no(k, "Not on final.");
    if (c->man == MAN_S)
        return no(k, "Already making s-turns.");
    if (c->man == MAN_360)
        return no(k, "Already making a 360.");
    if (c->turn_270)
        return no(k, "Already making a 270.");
    if (c->turning || c->man != MAN_NONE)
        return no(k, "Not established on final.");
    if (pattern_s_turns(k->s, c, dir, n) != 0) {
        tell(k, "Not enough distance remaining on final for %d s-turn%s.", n, n == 1 ? "" : "s");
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
        return no(k, "Must specify runway to hold short of.");
    surf = sbx_apt_find(&k->s->apt, SBX_RUNWAY, w, &end);
    if (surf < 0 || (x = net_runway(&k->s->g, surf)) == NULL)
        return no(k, "Runway not found in airport file.");
    if (!(arriving(c) || (c->pub.on_ground && c->pub.st == SBX_ST_LANDING && c->way == NULL)) || ground_rolling_view(k->s, c, &rv) != 0)
        return no(k, "Not in pattern or arriving.");
    if (surf == c->rw_surf || !seg_cross(rv.o, rw_at(&rv, rv.len, 0.0), x->a, x->b, &t)) {
        tell(k, "Runway %s and runway %s do not intersect.", runway_of(k), rw_name(&k->s->g, surf, end));
        return -1;
    }
    /* room to land and stop before it */
    v = c->pub.on_ground ? ac_fps(c) : c->t->final_kt * KT;
    room = t * rv.len - HOLD_RUNWAY_FT - c->t->length_ft / 2.0 - (c->pub.on_ground ? rw_u(&rv, c->p) : rv.thr + aim_ft(&rv, c->t));
    need = v * 1.5 + v * v / (2.0 * 0.85 * c->t->brake * KT);
    if (room < need) {
        tell(k, "Unable: only %.0f feet to stop before runway %s.", fmax(room, 0.0), rw_name(&k->s->g, surf, end));
        return -1;
    }
    c->lahso = surf;
    c->pub.landing = SBX_LAND_FULL_STOP;
    return 0;
}

static int leave_to(call *k, int side)
{
    ac *c = k->c;
    if (c->pub.on_ground && c->pub.st == SBX_ST_LANDING) {
        if (c->way != NULL && c->way->req.kind == W_EXIT) {
            if (c->s > c->way->s_off - 60.0)
                return no(k, "Already leaving the runway.");
            ground_no_way(c); /* chooses again */
            c->pause_s = 5.0;
        }
    } else if (!on_final(c) && !(c->nav == NAV_PATH && c->leg == SBX_ST_FINAL && airborne(c)))
        return no(k, "Not landed or on final.");
    c->exit_side = side;
    return 0;
}

static int do_el(call *k) { return leave_to(k, SBX_TURNOFF_LEFT); }
static int do_er(call *k) { return leave_to(k, SBX_TURNOFF_RIGHT); }

/* ---- transponder, radio --------------------------------------------------------------------------- */

static int squawk(call *k)
{
    char w[16];
    int i, v = 0;
    next_word(k->args, w, sizeof w);
    for (i = 0; i < 4 && w[i] >= '0' && w[i] <= '7'; i++)
        v = v * 10 + (w[i] - '0');
    if (i != 4 || w[4] != '\0')
        return no(k, "Invalid squawk code.");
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
        return no(k, "Say what?");
    sim_emit(k->s, SBX_SAY_RADIO, k->id, khz, text);
    return 0;
}

/* ---- flight plan ------------------------------------------------------------------------------------- */

static int file_plan(call *k, char rules, const char *example)
{
    char type[SBX_TYPE_MAX + 2], alt[16], dep[16], word[64], last[64] = "", route[SBX_ROUTE_MAX + 1];
    const char *p = next_word(k->args, type, sizeof type);
    size_t n = 0, words = 0, i;
    double ft;
    p = next_word(p, alt, sizeof alt);
    p = next_word(p, dep, sizeof dep);
    if (p[0] == '\0') {
        tell(k, "Not enough parameters. Example: \"%s\"", example);
        return -1;
    }
    if (word_num(alt, 1.0, 60000.0, &ft) != 0)
        return no(k, "Invalid altitude.");
    if (ft < 1000.0)
        ft *= 100.0; /* 220: a flight level */
    if (ft > 60000.0)
        return no(k, "Invalid altitude.");
    route[0] = '\0';
    while (p[0] != '\0') { /* all but the last word are the route */
        p = next_word(p, word, sizeof word);
        if (last[0] != '\0') {
            size_t len = strlen(last);
            if (n + len + 2u > sizeof route)
                return no(k, "Too long.");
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
        return no(k, "The route begins and ends with the airports.");
    sbx_sim_amend(k->s, k->id, type, dep, last, (int)ft, rules, route, NULL);
    return 0;
}

static int do_fp(call *k) { return file_plan(k, 'I', "fp b738 220 kbos lucos sey parch ccc rober kjfk"); }
static int do_vp(call *k) { return file_plan(k, 'V', "vp c172 8500 kbos dct gps kalb"); }

static int do_remarks(call *k)
{
    if (k->args[0] == '\0')
        return no(k, "Not enough parameters.");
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
        if (other != NULL)
            tell(k, "%s is taken.", cs);
        else
            tell(k, "%s is not a callsign, or taken.", cs);
        return -1;
    }
    copy_str(k->c->pub.callsign, sizeof k->c->pub.callsign, cs);
    return 0;
}

/* ---- the simulation ------------------------------------------------------------------------------------- */

static int do_p(call *k)
{
    k->s->st.paused = 1;
    tell(k, "Paused.");
    return 0;
}

static int do_un(call *k)
{
    if (k->s->st.ms >= MS_MAX)
        return no(k, TOO_OLD);
    k->s->st.paused = 0;
    tell(k, "Unpaused.");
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
    tell(k, "%u aircraft deleted.", (unsigned)n);
    return 0;
}

static int seconds(call *k, int max, int *out, const char **rest)
{
    char w[16];
    *rest = next_word(k->args, w, sizeof w);
    if (slice_to_int(slice_cstr(w), 1, max, out) != 0) {
        tell(k, "How many seconds? 1 to %d.", max);
        return -1;
    }
    return 0;
}

static int do_in(call *k)
{
    const char *rest, *p;
    char w[24];
    int secs, inner;
    const sbx_cmd *cmd;
    uint32_t id;
    if (seconds(k, 86400, &secs, &rest) != 0)
        return -1;
    /* What will be asked then has to make sense now. */
    p = next_word(rest, w, sizeof w);
    cmd = sbx_cmd_find(w, strlen(w));
    while (cmd != NULL && strcmp(cmd->name, "in") == 0) {
        p = next_word(p, w, sizeof w);
        if (slice_to_int(slice_cstr(w), 1, 86400, &inner) != 0)
            return no(k, "How many seconds? 1 to 86400.");
        p = next_word(p, w, sizeof w);
        cmd = sbx_cmd_find(w, strlen(w));
    }
    if (w[0] == '\0')
        return no(k, "Which command? Example: \"in 30 cto\"");
    if (cmd == NULL) {
        tell(k, "Invalid command: %s", w);
        return -1;
    }
    if ((cmd->flags & SBX_C_DESK) || strcmp(cmd->name, "back") == 0 || strcmp(cmd->name, "skip") == 0) {
        tell(k, "\"%s\" cannot wait.", cmd->name);
        return -1;
    }
    if ((cmd->flags & SBX_C_AIRCRAFT) && k->c == NULL) {
        tell(k, "\"%s\" needs an aircraft.", cmd->name);
        return -1;
    }
    id = (cmd->flags & SBX_C_AIRCRAFT) ? k->id : 0;
    if (sim_later(k->s, id, k->s->st.ms + (uint32_t)secs * 1000u, rest, 0) != 0)
        return no(k, "Too many commands are waiting.");
    return 0;
}

static int do_back(call *k)
{
    const char *rest;
    int secs, got;
    if (seconds(k, SBX_REWIND_S, &secs, &rest) != 0)
        return -1;
    if (k->s->queued)
        return no(k, "\"back\" cannot wait.");
    got = sbx_sim_rewind(k->s, secs);
    k->c = NULL;
    if (got < 0)
        return no(k, "There is nothing to go back to.");
    tell(k, "Went back %d seconds. Paused.", got);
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
        return no(k, "\"skip\" cannot wait.");
    if ((uint32_t)secs * 1000u > MS_MAX - k->s->st.ms)
        return no(k, TOO_OLD);
    k->s->depth--;
    for (i = 0; i < secs * 1000 / (int)SBX_STEP_MS; i++)
        sim_advance(k->s, NULL, NULL, 1);
    k->s->depth++;
    k->c = NULL;
    for (j = 0; j < k->s->st.n; j++)
        k->s->st.a[j].pub.jumps++;
    tell(k, "Went on %d seconds.", secs);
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
    else if (w[0] != '\0')
        return no(k, "On or off?");
    tell(k, "%s is %s.", k->cmd->name, *v ? "on" : "off");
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
        return no(k, "No elapsed time yet!");
    if (a + d == 0)
        return no(k, "No operations yet!");
    tell(k, "Elapsed time: %.0f minutes. Total operations: (arr/dep/both) %u/%u/%u - Operations per minute: (arr/dep/both) %.2f/%.2f/%.2f",
         min, a, d, a + d, a / min, d / min, (a + d) / min);
    return 0;
}

static int do_seed(call *k)
{
    char w[24];
    uint64_t v;
    next_word(k->args, w, sizeof w);
    if (slice_to_u64(slice_cstr(w), 10, &v) != 0)
        return no(k, "Which number? Example: \"seed 7\"");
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
        return no(k, "Not airborne.");
    next_word(k->args, w, sizeof w);
    if (heading(k, w, &hdg) != 0)
        return no(k, "Invalid heading.");
    break_off(k);
    c->dep_hdg = -1.0;
    c->pub.hdg = c->pub.track = hdg;
    c->pub.bank = c->pub.turn_dps = 0.0;
    c->pub.jumps++;
    fly_heading(c, hdg, 0);
    return 0;
}

static int do_sln(call *k)
{
    ac *c = k->c;
    if (!airborne(c))
        return no(k, "Not airborne.");
    if (do_spd(k) != 0)
        return -1;
    c->pub.gs_kt = c->hold_kt;
    c->pub.jumps++;
    return 0;
}

static int do_getcoords(call *k)
{
    const sbx_ac *p = &k->c->pub;
    tell(k, "%.5f %.5f, %.0f ft, heading %03.0f, %.0f kt", p->pos.lat, p->pos.lon, p->alt_ft, to_mag(k->s, p->hdg), p->gs_kt);
    return 0;
}

static int do_moveto(call *k)
{
    ac *c = k->c;
    char a[32], b[32];
    xy to;
    next_word(next_word(k->args, a, sizeof a), b, sizeof b);
    if (b[0] == '\0')
        return no(k, "Invalid coordinates.");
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
    tell(k, "Nothing to change: approach and tower work the same here.");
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
            return no(k, "An airline has three letters. Example: \"setairline EIN\"");
    if (i != 0 && i != 3u)
        return no(k, "An airline has three letters. Example: \"setairline EIN\"");
    copy_str(k->s->st.airline, sizeof k->s->st.airline, w);
    if (i == 0)
        tell(k, "Airliners get the airport's airlines again.");
    return 0;
}

/* ---- adding ---------------------------------------------------------------------------------------------------- */

static int do_add(call *k)
{
    char text[300] = "";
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
    {"taxi", do_taxi},       {"hold", do_hold},         {"res", do_res},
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

int sbx_sim_command(sbx_sim *s, uint32_t id, const char *line, sbx_out_fn out, void *ctx)
{
    call k;
    char word[24], args[SBX_LINE_MAX + 1], clean[2u * SBX_LINE_MAX];
    const char *p;
    size_t i, n;
    int rc = -1;
    memset(&k, 0, sizeof k);
    k.s = s;
    k.id = id;
    k.out = out;
    k.ctx = ctx;
    copy_text(clean, sizeof clean, line);
    p = next_word(clean, word, sizeof word);
    n = strlen(p);
    while (n > 0 && blank(p[n - 1u]))
        n--;
    if (n > SBX_LINE_MAX)
        return no(&k, "Too long.");
    memcpy(args, p, n);
    args[n] = '\0';
    k.args = args;
    k.cmd = sbx_cmd_find(word, strlen(word));
    if (k.cmd == NULL) {
        tell(&k, "Invalid command: %s", word);
        return -1;
    }
    if (k.cmd->flags & SBX_C_DESK) {
        tell(&k, "\"%s\" is not a command for the simulation.", k.cmd->name);
        return -1;
    }
    k.c = id != 0 ? sim_get(s, id) : NULL;
    if ((k.cmd->flags & SBX_C_AIRCRAFT) && k.c == NULL) {
        tell(&k, "\"%s\" needs an aircraft.", k.cmd->name);
        return -1;
    }
    if (!s->have_apt && (k.cmd->group == SBX_G_ADD || k.c != NULL))
        return no(&k, "No airport loaded.");
    if (s->depth == 0 && !s->queued && k.c != NULL) {
        if (sim_first_lines(s, id) != 0)
            return no(&k, "Its first commands are still being carried out. Try again in a moment.");
        k.c = sim_get(s, id);
        if (k.c == NULL)
            return no(&k, "The aircraft is gone.");
    }
    if (s->depth == 0)
        s->work = WAY_WORK_MAX;
    s->depth++;
    for (i = 0; i < sizeof todo / sizeof todo[0]; i++)
        if (strcmp(todo[i].name, k.cmd->name) == 0) {
            rc = todo[i].fn(&k);
            break;
        }
    s->depth--;
    if (s->depth == 0) {
        ac *c = id != 0 ? sim_get(s, id) : NULL;
        if (c != NULL) { /* the answer already says what it does now */
            if (rc == 0)
                ground_told(s, c);
            ac_refresh(s, c);
        }
        sim_remove_dead(s);
    }
    return rc;
}
