/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab's map: the aircraft, taxi routes and new aircraft by
 * clicking. See ui_sbxctl.h. */
#include "gui/ui_sbxact.h"
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"

#include "sweatbox/types.h"

#include <math.h>
#include <string.h>

#define NM SBV_FT_PER_NM
#define RAD (3.14159265358979323846 / 180.0)
#define FINAL_NM 20.0     /* how far out a final is drawn */
#define REST_S 0.12       /* so long the mouse is still: then what a click adds is worked out exactly */
#define REACH 15.0        /* so near to an aircraft the mouse is on it */
#define SESSION_AIRPORTS 128u /* that a session has at most */
#define TIP_S 0.6         /* ... and then what can be done with a place that was clicked is said */

static const struct nk_color C_AC = {214, 223, 236, 255};
static const struct nk_color C_AC_PARKED = {146, 164, 190, 255};
static const struct nk_color C_EDGE = {8, 10, 14, 220};
static const struct nk_color C_TAG = {18, 23, 31, 228};
static const struct nk_color C_NEXT = {190, 218, 255, 255}; /* what a click would add to a way */
static const struct nk_color C_PAVED = {34, 39, 47, 255};   /* the middle of what is only outlined */
static const struct nk_color C_NONE = {0, 0, 0, 0};

#define ANSWER_S 15.0       /* a command that is not answered after this is lost */
#define OWN_S 1.5           /* the server shows the way it was told in this time after the answer */

/* ---- the airports ------------------------------------------------------------------------------ */

/* The airport of an aircraft, as the map names it. "": the first one, as a session with one airport has it. */
static const char *home(const ctl *t, const v2_sbx_aircraft *a)
{
    return a == NULL || a->at[0] == '\0' || strcmp(a->at, sbc_airport_no(t->c, 0)) == 0 ? "" : a->at;
}

static const char *sel_home(const ctl *t) { return home(t, ctl_sel(t)); }

/* The layout where the aircraft selected is. */
static const sbx_apt *sel_apt(const ctl *t) { return sbc_apt(t->c, sel_home(t)); }

/* What the map is told next is about this one of sel_home. */
static void about(ctl *t, const char *icao) { sbc_about(t->c, icao[0] != '\0' ? icao : sbc_airport_no(t->c, 0)); }

static void route_free(ctl *t)
{
    sbr_end(&t->route);
    t->ways = NULL; /* the map's */
    t->held = t->pen = t->seen_is = 0;
}

void ctl_way_leave(ctl *t, const char *icao)
{
    t->plan_line[0] = '\0';
    t->marks_gen = 0;
    if (t->ways != NULL && t->ways == sbc_ways(t->c, icao, 0))
        route_free(t);
}

/* ---- where the aircraft are ----------------------------------------------------------------- */

const ctl_pose *ctl_pose_of(const ctl *t, uint64_t id)
{
    int i;
    for (i = 0; i < t->npose; i++)
        if (t->pose[i].id == id)
            return &t->pose[i];
    return NULL;
}

void ctl_poses(ctl *t)
{
    static ctl_pose next[sizeof t->pose / sizeof t->pose[0]];
    size_t i;
    int n = 0;
    sbp_frame f;
    f.dt = fmax(t->f->now - t->pose_at, 0.0);
    f.net_ms = t->f->net_ms;
    f.paused = t->s->paused;
    t->pose_at = t->f->now;
    for (i = 0; i < t->v->nac && n < (int)(sizeof next / sizeof next[0]); i++) {
        const v2_sbx_aircraft *a = &t->v->ac[i];
        const sbx_apt *d = sbc_apt(t->c, home(t, a));
        const sbxc_airport *own = d == NULL ? sbxc_airport_of(sbw_box(t->w), ctl_airport_of(t, a)) : NULL;
        const ctl_pose *was = (int)i < t->npose && t->pose[i].id == a->session ? &t->pose[i] : ctl_pose_of(t, a->session);
        f.magvar = d != NULL ? d->magvar : own != NULL ? -0.1 * own->r.var10 : 0.0;
        if (sbp_step(&next[n++], was, a, &f))
            t->moving = 1;
    }
    memcpy(t->pose, next, (size_t)n * sizeof next[0]);
    t->npose = n;
}

static double length_ft(const v2_sbx_aircraft *a)
{
    return a->helo ? 42.0 : a->weight == 'S' ? 28.0 : a->weight == 'M' ? 58.0 : a->weight == 'H' ? 210.0 : 122.0;
}

/* The second line of a label: in the air the altitude, the one it was told and the speed ("025â050 210"); of one that waits what
 * for. The rest on the ground says no more than its callsign. all: selected, or under the mouse. "": no second line. */
static void label_text(const v2_sbx_aircraft *a, const ctl_pose *p, int all, char *out, size_t cap)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    if (!a->on_ground) {
        int is = (int)((p->alt_ft < 0.0 ? 0.0 : p->alt_ft + 50.0) / 100.0), to = a->want_alt >= 0 ? (a->want_alt + 50) / 100 : is;
        gm_str_zpad(&s, (uint64_t)is, 3);
        if (to != is && a->st != SBX_ST_FINAL && a->st != SBX_ST_LANDING) { /* on final it goes by the approach */
            gm_str_puts(&s, "\xe2\x86\x92");
            gm_str_zpad(&s, (uint64_t)to, 3);
        } else
            gm_str_puts(&s, a->vs_fpm > 200 ? "\xe2\x86\x91" : a->vs_fpm < -200 ? "\xe2\x86\x93" : "");
        gm_str_putc(&s, ' ');
        gm_str_zpad(&s, (uint64_t)(p->gs_kt + 0.5), 1);
    } else if (sct_waits(a) == V2_SBX_WAITS_YOU) {
        if (a->st == SBX_ST_HOLD_SHORT)
            gm_str_fmt(&s, T(gui_sweatbox_map_tag_short_of), a->hold_short);
        else
            gm_str_puts(&s, a->st == SBX_ST_POSITION ? T(gui_sweatbox_map_tag_lined_up) : a->st == SBX_ST_STOPPED ? T(gui_sweatbox_map_tag_go)
                            : a->st == SBX_ST_CLEAR ? T(gui_sweatbox_map_tag_clear) : a->status);
    } else if (all) {
        gm_str_puts(&s, a->type);
        if (a->runway[0] != '\0' && a->st != SBX_ST_PARKED) {
            gm_str_puts(&s, " \xe2\x86\x92");
            gm_str_puts(&s, a->runway);
        }
    }
}

/* Can it be the other one of an instruction? What is seen at a glance; the rest is for the simulation to say. */
static int can_be_meant(const ctl *t, const v2_sbx_aircraft *a)
{
    const v2_sbx_aircraft *me = ctl_sel(t);
    return me != NULL && a->session != me->session && a->st != SBX_ST_PARKED && a->on_ground == me->on_ground &&
           (!t->act->follows || sca_may_land_behind(&t->act->seen, a));
}

/* A thin line from the aircraft selected to the one that goes before it, from ring to ring. */
static void draw_behind(ctl *t, uint64_t ac, struct nk_color col)
{
    const ctl_pose *me = ctl_pose_of(t, t->sel), *it = ctl_pose_of(t, ac);
    const double gap = 16.0 / sbc_view(t->c)->ppf;
    sbv_xy p[2];
    double dx, dy, far_off;
    if (me == NULL || it == NULL)
        return;
    p[0] = sbc_xy(t->c, me->at);
    p[1] = sbc_xy(t->c, it->at);
    dx = p[1].x - p[0].x;
    dy = p[1].y - p[0].y;
    far_off = hypot(dx, dy);
    if (far_off < 3.0 * gap)
        return;
    p[0].x += dx * gap / far_off;
    p[0].y += dy * gap / far_off;
    p[1].x -= dx * gap / far_off;
    p[1].y -= dy * gap / far_off;
    sbc_dashed(t->c, SBC_UNDER, p, 2, 1.4f, 3.0f, 5.0f, col);
}

/* The aircraft that the line names, or else the one that the aircraft selected waits for now. */
static void draw_other(ctl *t)
{
    const v2_sbx_aircraft *me = ctl_sel(t), *it;
    if (t->other_ac != 0) {
        draw_behind(t, t->other_ac, NAV_LOOKED);
        return;
    }
    it = me != NULL && me->waits == V2_SBX_WAITS_BEHIND && me->behind[0] != '\0' ? sbxc_by_callsign(sbw_box(t->w), me->behind) : NULL;
    if (it != NULL)
        draw_behind(t, it->session, NAV_GIVEN);
}

static struct nk_color faint(struct nk_color c)
{
    c.a = (nk_byte)(c.a * 2 / 5);
    return c;
}

/* Its airport is a ring, which says how many there are: they are not drawn one over the other. */
static int in_ring(const ctl *t, const v2_sbx_aircraft *a)
{
    return a->on_ground && a->session != t->sel && a->session != t->other_ac && sbc_is_ring(t->c, home(t, a));
}

static void draw_aircraft(ctl *t, uint64_t hover)
{
    double ppf = sbc_view(t->c)->ppf;
    int i, pass;
    for (pass = 0; pass < 2; pass++) /* the one selected above the others */
        for (i = 0; i < t->npose; i++) {
            const ctl_pose *p = &t->pose[i];
            const v2_sbx_aircraft *a = &t->v->ac[i];
            int sel = p->id == t->sel, waits = sct_waits(a) == V2_SBX_WAITS_YOU, wrong = ctl_error_of(t, p->id) != NULL;
            const int other = p->id == t->other_ac && !sel, quiet = t->naming && !sel && !other && !can_be_meant(t, a);
            sbv_xy at = sbc_xy(t->c, p->at);
            struct nk_color col = wrong ? GW_ERR : waits ? GW_WARN : a->st == SBX_ST_PARKED ? C_AC_PARKED : C_AC;
            double dir = sbc_dir(t->c, p->at, p->dir), feet = length_ft(a);
            float half = (float)(feet * ppf / 2.0);
            char two[40];
            sbc_tag_def d;
            struct nk_rect box;
            double x, y;
            const sbv_view *v;
            if (sel != pass || in_ring(t, a))
                continue;
            half = half < 8.0f ? 8.0f : half;
            col = quiet ? faint(col) : col;
            sbc_aircraft(t->c, sel ? SBC_OVER : SBC_UNDER, at, dir, (char)(a->engine | 0x20), feet, 16.0f,
                         sel ? nk_rgb(255, 255, 255) : col, sel ? GW_ACCENT : quiet ? faint(C_EDGE) : C_EDGE);
            if (sel)
                sbc_symbol(t->c, SBC_UNDER, at, SBC_RING, half + 6.0f, 2.0f, GW_ACCENT);
            else if (other)
                sbc_symbol(t->c, SBC_UNDER, at, SBC_RING, half + 6.0f, 2.0f, NAV_LOOKED);
            else if (p->id == hover)
                sbc_symbol(t->c, SBC_UNDER, at, SBC_RING, half + 6.0f, 1.0f, GW_DIM);
            if (!a->on_ground && ppf < 0.02) { /* where it will be in a minute */
                sbv_xy q[2];
                double trk = sbc_dir(t->c, p->at, p->track) * RAD, ft = p->gs_kt * NM / 60.0;
                q[0] = at;
                q[1].x = at.x + ft * sin(trk);
                q[1].y = at.y + ft * cos(trk);
                sbc_line(t->c, SBC_UNDER, q, 2, 1.0f, 0.0f, nk_rgba(col.r, col.g, col.b, quiet ? 45 : 110));
            }
            v = sbc_view(t->c);
            sbv_screen(v, at, &x, &y);
            if (x < (double)v->x || y < (double)v->y || x > (double)(v->x + v->w) || y > (double)(v->y + v->h))
                continue; /* only its nose is in view, or its line */
            box = nk_rect((float)x - half * 0.8f, (float)y - half * 0.8f, half * 1.6f, half * 1.6f);
            sbc_avoid(t->c, box);
            memset(&d, 0, sizeof d);
            d.key = p->id & ((1ull << 47) - 1u);
            d.key = d.key ? d.key : 1u;
            d.must = sel || other;
            d.stays = p->id == hover;
            d.less = d.stays;
            /* who flies there matters more than the names of fixes, but for the next one of the aircraft selected */
            d.prio = p->id == hover || other ? 99 : quiet ? 4 : !a->on_ground ? 97 : wrong || waits ? 80 : a->st == SBX_ST_PARKED ? 5 : 40;
            d.at = at;
            d.gap = half + 6.0f;
            d.leader = 1;
            d.far_out = a->on_ground ? 0.0f : 48.0f;
            d.lines = a->on_ground && !d.must ? SBV_LINES_RATHER : SBV_LINES_NEVER; /* in a queue on the way there may be no other room */
            d.back = sel ? nk_rgba(24, 52, 94, 240) : C_TAG;
            d.edge = sel ? GW_ACCENT : other ? NAV_LOOKED : wrong && !quiet ? GW_ERR : C_NONE;
            if (sel) { /* away from its line */
                d.to_x = -t->nav->lead_x;
                d.to_y = -t->nav->lead_y;
            }
            d.line[0] = a->callsign;
            d.col[0] = sel ? nk_rgb(255, 255, 255) : col;
            label_text(a, p, sel || p->id == hover, two, sizeof two);
            if (two[0] != '\0') {
                d.line[1] = two;
                d.col[1] = waits ? GW_WARN : sel ? nk_rgb(170, 192, 222) : GW_DIM;
                d.col[1] = quiet ? faint(d.col[1]) : d.col[1];
            }
            sbc_tag(t->c, &d);
        }
}

/* The aircraft under the mouse, the nearest first: the one whose label it is on, else those whose symbol is there. */
#define UNDER_MAX 12
static int aircraft_at(const ctl *t, float mx, float my, uint64_t *out)
{
    const uint64_t key = sbc_tag_at(t->c, mx, my), low = (1ull << 47) - 1u;
    double off[UNDER_MAX], ppf = sbc_view(t->c)->ppf;
    int i, k, n = 0;
    for (i = 0; i < t->npose; i++) {
        double x, y, d;
        if (in_ring(t, &t->v->ac[i]))
            continue;
        if (key != 0 && ((t->pose[i].id & low) == key || (t->pose[i].id & low) == 0)) {
            out[0] = t->pose[i].id;
            return 1;
        }
        sbv_screen(sbc_view(t->c), sbc_xy(t->c, t->pose[i].at), &x, &y);
        d = hypot(x - (double)mx, y - (double)my);
        if (d >= fmax(REACH, length_ft(&t->v->ac[i]) * ppf / 2.0))
            continue;
        if (n == UNDER_MAX && off[n - 1] <= d)
            continue;
        for (k = n < UNDER_MAX ? n++ : n - 1; k > 0 && off[k - 1] > d; k--) {
            off[k] = off[k - 1];
            out[k] = out[k - 1];
        }
        off[k] = d;
        out[k] = t->pose[i].id;
    }
    return n;
}

/* Which of them a click takes: the nearest, and the next one when the last click at this place took one of them. In the order
 * of their numbers, so that each has its turn while they move. now: the one that was taken last. */
static uint64_t click_takes(const ctl *t, uint64_t now, float mx, float my, const uint64_t *id, int n)
{
    uint64_t next = 0, first = 0;
    int i, again = 0;
    if (n == 0)
        return 0;
    for (i = 0; i < n; i++) {
        again |= id[i] == now;
        first = first == 0 || id[i] < first ? id[i] : first;
        next = id[i] > now && (next == 0 || id[i] < next) ? id[i] : next;
    }
    if (!again || t->click_ac != now || hypotf(mx - t->click_x, my - t->click_y) > 4.0f)
        return id[0];
    return next != 0 ? next : first;
}

/* Everything there is for one aircraft, from a right click on it: the menu "More" of its panel belongs here, at x, y. */
static void menu_for(ctl *t, uint64_t ac, float x, float y)
{
    ctl_menu_open(t, ac, x, y);
}

static void mark_stands(ctl *t)
{
    size_t i, k;
    if (sbc_airports(t->c) == 0 || t->marks_gen == t->v->gen + 1u)
        return;
    t->marks_gen = t->v->gen + 1u;
    sbc_mark_none(t->c);
    for (i = 0; i < t->v->nac; i++) {
        const v2_sbx_aircraft *a = &t->v->ac[i];
        const sbx_apt *d = a->on_ground && a->on[0] != '\0' && a->st == SBX_ST_PARKED ? sbc_apt(t->c, home(t, a)) : NULL;
        if (d == NULL)
            continue;
        about(t, home(t, a));
        for (k = 0; k < d->ns; k++)
            if (d->s[k].kind == SBX_PARKING && strcmp(d->s[k].name, a->on) == 0)
                sbc_mark(t->c, (int)k, SBC_MARK_TAKEN);
    }
    sbc_about(t->c, "");
}

/* ---- taxi ------------------------------------------------------------------------------------ */

/* What runway or place does the line lead to? The last word before hs. */
static void goes_to(const char *line, char *out, size_t cap)
{
    const char *last = "";
    size_t n = 0;
    line += strcspn(line, " ");
    for (;;) {
        size_t k;
        line += strspn(line, " ");
        k = strcspn(line, " ");
        if (k == 0 || (k == 2u && (line[0] | 0x20) == 'h' && (line[1] | 0x20) == 's'))
            break;
        last = line;
        n = k;
        line += k;
    }
    if (n >= cap)
        n = 0;
    memcpy(out, last, n);
    out[n] = '\0';
}

static void who_taxies(const ctl *t, const v2_sbx_aircraft *a, int push, sbr_who *w)
{
    sct_who_taxies(sel_apt(t), ctl_wind_at(t, ctl_airport_of(t, a)), ctl_in_use(t, ctl_airport_of(t, a), NULL), a, sbxc_route(sbw_box(t->w), a->session), push, ctl_way_line(t), w);
}

/* The way that it was told and that is known here, or else where it was told to leave the runway: a number for each, 0: none. */
static uint32_t told_way(const ctl *t, const v2_sbx_aircraft *a)
{
    const v2_sbx_route *r = sbxc_route(sbw_box(t->w), a->session);
    const char *p = a->exit;
    uint32_t n = a->exit_side == 0 ? 0 : a->exit_side < 0 ? 1u : 2u;
    if (r != NULL)
        return r->way;
    for (; *p != '\0'; p++)
        n = n * 31u + (unsigned char)*p;
    return n != 0 ? n | 0x80000000u : 0;
}

/* The ways of the airport where the aircraft selected is. A route on those of another one is gone. */
static const sbr *ways_of(ctl *t)
{
    sbr *w = sbc_ways(t->c, sel_home(t), 1);
    if (w != t->ways)
        route_free(t);
    t->ways = w;
    return w;
}

void ctl_plan(ctl *t)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    const char *path = ctl_way_line(t) + 4; /* "taxi", "push" */
    sbr_who who;
    sbx_pt from;
    int moved, push = ctl_pushing(t);
    if ((!ctl_taxiing(t) && !push) || sel_apt(t) == NULL || (!push && path[strspn(path, " ")] == '\0') || ways_of(t) == NULL) {
        t->planned = 0;
        t->plan_line[0] = '\0';
        return;
    }
    from.lat = a->lat_e7 * 1e-7;
    from.lon = a->lon_e7 * 1e-7;
    moved = (gm_dist_nm(from.lat, from.lon, t->plan_from.lat, t->plan_from.lon) * NM > 40.0 && t->f->now - t->plan_at > 0.7) ||
            t->plan_told != told_way(t, a);
    if (strcmp(t->plan_line, t->line) == 0 && t->route_ac == t->sel && !moved)
        return;
    gw_copy(t->plan_line, sizeof t->plan_line, t->line);
    t->route_ac = t->sel;
    t->plan_at = t->f->now;
    t->plan_from = from;
    t->plan_told = told_way(t, a);
    sbx_route_free(&t->plan);
    memset(&t->plan, 0, sizeof t->plan);
    t->plan_err[0] = '\0';
    path += strspn(path, " ");
    who_taxies(t, a, push, &who);
    t->planned = sbr_plan(t->ways, &who, path, &t->plan, t->plan_err, sizeof t->plan_err) == 0 ? 1 : -1;
}

/* The taxi route or push back in the line is this one now. Whom it lets go first stays in front of it. */
static void write_way(ctl *t, const char *way)
{
    char line[sizeof t->line];
    const size_t at = sct_way_at(t->line);
    gw_copy(line, sizeof line, t->line);
    gw_copy(line + at, sizeof line - at, way);
    ctl_write(t, line);
}

/* The route on the map belongs to the line: begun with it, and begun again when it was written by hand since. */
static int ready_route(ctl *t)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    sbr_who who;
    sbx_pt from;
    if (a == NULL || ways_of(t) == NULL)
        return -1;
    from.lat = a->lat_e7 * 1e-7;
    from.lon = a->lon_e7 * 1e-7;
    if (strcmp(t->route.line, ctl_way_line(t)) != 0 || t->route.line[0] == '\0' || t->way_ac != t->sel) {
        who_taxies(t, a, ctl_pushing(t), &who);
        sbr_begin(&t->route, &who, ctl_way_line(t));
        t->held = t->pen = 0;
    } else if ((gm_dist_nm(from.lat, from.lon, t->way_from.lat, t->way_from.lon) * NM > 40.0 || t->way_told != told_way(t, a)) && !t->pen) {
        who_taxies(t, a, ctl_pushing(t), &who);
        sbr_moved(t->ways, &t->route, &who);
        if (strcmp(t->route.line, ctl_way_line(t)) != 0) /* it leaves the runway somewhere else than it seemed */
            write_way(t, t->route.line);
    } else
        return 0;
    t->way_ac = t->sel;
    t->way_from = from;
    t->way_told = told_way(t, a);
    t->seen_is = 0;
    return 0;
}

static void gone_free(ctl_gone *g)
{
    sbx_route_free(&g->way);
    memset(g, 0, sizeof *g);
}

void ctl_way_free(ctl *t)
{
    int i;
    route_free(t);
    for (i = 0; i < GONE_MAX; i++)
        gone_free(&t->gone[i]);
}

void ctl_way_sent(ctl *t)
{
    const ctl_sent *c = &t->sent[(t->sent_at + SENT_MAX - 1) % SENT_MAX];
    ctl_gone *g = NULL;
    int i;
    if (t->planned != 1 || t->plan.npt < 2u || t->route_ac != t->sel || c->cmd == 0 || c->ac != t->sel || strcmp(c->line, t->plan_line) != 0)
        return;
    for (i = 0; i < GONE_MAX; i++) /* the one before for this aircraft, else a free one, else the oldest */
        if (g == NULL || (g->ac != t->sel && (t->gone[i].ac == t->sel || (g->ac != 0 && (t->gone[i].ac == 0 || t->gone[i].at < g->at)))))
            g = &t->gone[i];
    gone_free(g);
    g->ac = t->sel;
    g->cmd = c->cmd;
    g->routes = sbxc_routes(sbw_box(t->w), t->sel);
    g->at = t->f->now;
    g->push = strncmp(c->line + sct_way_at(c->line), "push", 4) == 0;
    g->way = t->plan;
    memset(&t->plan, 0, sizeof t->plan);
    t->planned = 0;
    t->plan_line[0] = '\0';
}

/* Those that the server has shown since, refused or lost go. */
static void look_at_gone(ctl *t)
{
    int i;
    for (i = 0; i < GONE_MAX; i++) {
        ctl_gone *g = &t->gone[i];
        const v2_sbx_aircraft *a;
        int said;
        if (g->ac == 0)
            continue;
        a = sbxc_aircraft(sbw_box(t->w), g->ac);
        said = t->result[g->cmd % sizeof t->result];
        if (said == 0) /* one that comes before the answer is of something else */
            g->routes = sbxc_routes(sbw_box(t->w), g->ac);
        if (said == 1 && g->done <= 0.0)
            g->done = t->f->now;
        if (a == NULL || said == 2 || sbxc_routes(sbw_box(t->w), g->ac) != g->routes || (!a->on_ground && a->st != SBX_ST_FINAL) ||
            (said == 0 && t->f->now - g->at > ANSWER_S))
            gone_free(g);
        else
            t->moving = 1;
    }
}

static const ctl_gone *gone_of(const ctl *t, uint64_t ac)
{
    int i;
    for (i = 0; i < GONE_MAX && ac != 0; i++)
        if (t->gone[i].ac == ac)
            return &t->gone[i];
    return NULL;
}

/* Why a place cannot be put into the route: SBR_*. to: its name, NULL: it has none. */
static void why_not(const ctl *t, int why, const char *to, char *z, size_t cap)
{
    if (ctl_pushing(t) && sbr_why(&t->route)[0] != '\0') /* no room to turn, too far, a runway */
        gw_copy(z, cap, sbr_why(&t->route));
    else if (why == SBR_NO_WAY && to != NULL)
        (void)text_snprintf(z, cap, T(gui_sweatbox_map_no_way), to);
    else
        gw_copy(z, cap, why == SBR_NO_WAY ? T(gui_sweatbox_map_no_way_there) : why == SBR_LEFT_OUT ? T(gui_sweatbox_map_left_out)
                        : why == SBR_HOLDS_FULL ? T(gui_sweatbox_map_holds_full) : T(gui_sweatbox_map_points_full));
}

/* The route is another one now. why: it is not, and that place is not in it: SBR_*. */
static void put_route(ctl *t, int why, const char *to)
{
    char z[240];
    t->seen_is = t->click_ok = 0;
    if (why == 0) {
        write_way(t, t->route.line);
        return;
    }
    why_not(t, why, to, z, sizeof z);
    sbw_say(t->w, SBW_WARN, why == SBR_LEFT_OUT && !ctl_pushing(t) ? T(gui_sweatbox_map_left_out_back) : z);
}

static sbr_place place_of(const ctl *t, const sbc_hit *h)
{
    sbr_place p;
    p.surface = h->surface;
    p.at = sbc_pt(t->c, h->at);
    return p;
}

/* The end of the runway that is nearer to that place. For a route taxi_at has put the place where the end is. */
static const char *end_name(const ctl *t, const sbr_place *p)
{
    const sbx_surface *r = &sel_apt(t)->s[p->surface];
    return sbx_dist_ft(r->pt[0], p->at) <= sbx_dist_ft(r->pt[r->npt - 1u], p->at) ? r->name : r->name2;
}

/* What is said for a runway that one crosses, or holds short of: the end that is in use. */
static const char *used_name(const ctl *t, const sbr_place *p)
{
    const char *use = sct_end_in_use(ctl_in_use(t, sel_home(t), NULL), &sel_apt(t)->s[p->surface]);
    return use != NULL ? use : end_name(t, p);
}

static const char *name_of(const ctl *t, const sbr_place *p)
{
    return p->surface == SBR_POINT ? NULL : sel_apt(t)->s[p->surface].kind == SBX_RUNWAY ? end_name(t, p) : sel_apt(t)->s[p->surface].name;
}

static void taxi_click(ctl *t, const sbr_place *p)
{
    int why;
    if (ready_route(t) != 0)
        return;
    why = sbr_click(t->ways, &t->route, p);
    put_route(t, why, name_of(t, p));
    t->click_ok = why == 0;
}

static void taxi_hold(ctl *t, const char *name)
{
    if (ready_route(t) != 0)
        return;
    put_route(t, sbr_hold(t->ways, &t->route, name), name);
}

/* It holds short there: a bar across its way p, at point i of n, and what for (name NULL: that is said elsewhere). */
static void draw_hold(ctl *t, const sbx_pt *way, size_t n, size_t i, const char *name, uint64_t key)
{
    const sbx_pt at = way[i];
    size_t a = i, b = i; /* the way leads from a to b there: the nearest points that are not at the same place */
    sbc_tag_def d;
    char z[96];
    memset(&d, 0, sizeof d);
    d.at = sbc_xy(t->c, at);
    while (a > 0 && sbx_dist_ft(way[a], at) <= 0.5)
        a--;
    while (sbx_dist_ft(way[a], at) <= 0.5 && b + 1u < n && sbx_dist_ft(way[b], at) <= 0.5)
        b++;
    if (a != b && sbx_dist_ft(way[a], way[b]) > 0.5) {
        const sbv_xy from = sbc_xy(t->c, way[a]), to = sbc_xy(t->c, way[b]);
        const double dx = to.x - from.x, dy = to.y - from.y, half = fmax(9.0 / sbc_view(t->c)->ppf, 40.0) / hypot(dx, dy);
        sbv_xy p[2];
        p[0].x = d.at.x - dy * half, p[0].y = d.at.y + dx * half;
        p[1].x = d.at.x + dy * half, p[1].y = d.at.y - dx * half;
        sbc_line(t->c, SBC_OVER, p, 2, 6.0f, 0.0f, C_PAVED);
        sbc_line(t->c, SBC_OVER, p, 2, 3.0f, 0.0f, GW_WARN);
    } else
        sbc_symbol(t->c, SBC_OVER, d.at, SBC_SQUARE, 4.0f, 0.0f, GW_WARN);
    if (name == NULL)
        return;
    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_hold_short), name);
    d.key = (1ull << 47) + key;
    d.must = 1; /* it is an instruction */
    d.gap = 13.0f;
    d.line[0] = z;
    d.col[0] = GW_WARN;
    d.back = C_TAG;
    d.small = 1;
    d.leader = 1;
    sbc_tag(t->c, &d);
}

/* How a way on the ground is drawn: as a flight (ui_sbxnavmap.c). */
enum { LOOK_NOW = 0,  /* it taxies there now */
       LOOK_LATER,    /* where it goes after that: behind a push back, or a landing */
       LOOK_PLANNED,  /* what the line would do */
       LOOK_NEXT,     /* and what a click would add to it */
       LOOK_FADES };  /* another one is being put together in its place */
static const struct {
    float width, tone, dash, gap;
} LOOK[] = {{3.0f, 1.0f, 0.0f, 0.0f}, {2.6f, 0.85f, 9.0f, 6.0f}, {4.0f, 1.0f, 0.0f, 0.0f}, {3.0f, 1.0f, 0.0f, 0.0f}, {2.0f, 0.32f, 0.0f, 0.0f}};

static void draw_piece(ctl *t, const sbx_pt *pt, size_t n, float width, float dash, float gap, struct nk_color col)
{
    sbv_xy p[512];
    size_t i, k, m;
    for (i = 0; i + 1u < n; i += m - 1u) { /* in pieces that overlap by a point */
        m = n - i > 512u ? 512u : n - i;
        for (k = 0; k < m; k++)
            p[k] = sbc_xy(t->c, pt[i + k]);
        sbc_dashed(t->c, SBC_UNDER, p, m, width, dash, gap, col);
    }
}

/* No name lies on it, but for those of its taxiways. */
static void keep_off(ctl *t, const sbx_pt *pt, size_t n, float half)
{
    sbv_xy p[2];
    size_t i;
    for (i = 1; i < n; i++) {
        p[0] = sbc_xy(t->c, pt[i - 1u]);
        p[1] = sbc_xy(t->c, pt[i]);
        sbc_beside(t->c, p, 2, half, 1);
    }
}

/* Half way along it, which way it goes: where there is room. */
static void way_arrow(ctl *t, const sbx_pt *pt, size_t n, int look, struct nk_color col)
{
    double all = 0.0, half, d;
    size_t i;
    for (i = 1; i < n; i++)
        all += sbx_dist_ft(pt[i - 1u], pt[i]);
    if (all * sbc_view(t->c)->ppf < 130.0)
        return;
    for (half = all / 2.0, i = 1; i < n; half -= d, i++) {
        sbv_xy a = sbc_xy(t->c, pt[i - 1u]), b = sbc_xy(t->c, pt[i]);
        d = sbx_dist_ft(pt[i - 1u], pt[i]);
        if (d <= 0.0 || half > d)
            continue;
        a.x += (b.x - a.x) * half / d;
        a.y += (b.y - a.y) * half / d;
        sbc_sign(t->c, SBC_OVER, a, SBN_SIGN_ARROW, look == LOOK_LATER ? 4.5f : 5.0f, atan2(b.x - sbc_xy(t->c, pt[i - 1u]).x, b.y - sbc_xy(t->c, pt[i - 1u]).y) / RAD,
                 look == LOOK_LATER ? 1.6f : 2.0f, col, C_NONE);
        return;
    }
}

/* A way, or a part of one. The first `back` pieces go tail first, behind a tug: hollow, as a track. */
static void draw_line(ctl *t, const sbx_pt *pt, size_t n, size_t back, int look, struct nk_color base)
{
    struct nk_color col = ctl_nav_mix(base, C_PAVED, LOOK[look].tone);
    float w = LOOK[look].width;
    if (n < 2u)
        return;
    back = back < n ? back : n - 1u;
    draw_piece(t, pt + back, n - back, w, LOOK[look].dash, LOOK[look].gap, col);
    if (back > 0) {
        draw_piece(t, pt, back + 1u, w + 3.0f, LOOK[look].dash, LOOK[look].gap, col);
        draw_piece(t, pt, back + 1u, w - 0.2f, 0.0f, 0.0f, C_PAVED);
    }
    if (look != LOOK_FADES && look != LOOK_NEXT) { /* not of what goes with the mouse: names would jump */
        keep_off(t, pt, n, w / 2.0f + 1.0f);
        way_arrow(t, pt, back + 1u, look, col);
        way_arrow(t, pt + back, n - back, look, col);
    }
}

/* Where a way ends. */
static void way_end(ctl *t, sbx_pt at, struct nk_color col)
{
    sbc_sign(t->c, SBC_OVER, sbc_xy(t->c, at), SBN_SIGN_END, 4.5f, 0.0, 1.0f, col, C_PAVED);
}

/* No name lies on this place, `half` units to each side. */
static void keep_clear(ctl *t, sbx_pt at, float half)
{
    double x, y;
    sbv_screen(sbc_view(t->c), sbc_xy(t->c, at), &x, &y);
    sbc_avoid(t->c, nk_rect((float)x - half, (float)y - half, 2.0f * half, 2.0f * half));
}

/* Where a push back ends: an outline of the aircraft as it will stand there. */
static void push_end(ctl *t, sbx_pt at, double nose, struct nk_color col)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    struct nk_color fill = ctl_nav_mix(col, C_PAVED, 0.3f);
    if (a == NULL)
        return;
    sbc_aircraft(t->c, SBC_OVER, sbc_xy(t->c, at), sbc_dir(t->c, at, nose), (char)(a->engine | 0x20), length_ft(a), 16.0f, fill, col);
    keep_clear(t, at, fmaxf(8.0f, (float)(length_ft(a) * sbc_view(t->c)->ppf / 2.0)) * 0.8f);
}

static sbx_pt pt_of(const v2_sbx_point *p)
{
    sbx_pt q;
    q.lat = p->lat_e7 * 1e-7;
    q.lon = p->lon_e7 * 1e-7;
    return q;
}

static void draw_holds(ctl *t, const v2_sbx_hold *h, size_t n, const v2_sbx_point *pt, size_t npt, unsigned held, uint64_t key)
{
    static sbx_pt p[V2_SBX_ROUTE_POINTS];
    const v2_sbx_aircraft *a = ctl_sel(t);
    size_t i;
    for (i = 0; i < npt; i++)
        p[i] = pt_of(&pt[i]);
    for (i = 0; i < n; i++)
        if ((held >> i & 1u) && h[i].at < npt && h[i].name[0] != '\0') /* where it stands its own label says it */
            draw_hold(t, p, npt, h[i].at, a->st == SBX_ST_HOLD_SHORT && strcmp(a->hold_short, h[i].name) == 0 ? NULL : h[i].name, key + i);
}

/* The same of a way that was worked out here. */
static void way_holds(ctl *t, const sbx_route *w, uint64_t key)
{
    size_t i;
    for (i = 0; i < w->nhold; i++)
        if (w->hold[i].at < w->npt)
            draw_hold(t, w->pt, w->npt, w->hold[i].at, w->hold[i].name, key + i);
}

/* What is left of the way that it is on: the points into p (room for one more than the record has), how many go tail first into *back. */
static size_t left_of(const ctl *t, const v2_sbx_route *r, const v2_sbx_aircraft *a, sbx_pt *p, size_t *back)
{
    const ctl_pose *pose = ctl_pose_of(t, a->session);
    double at[V2_SBX_ROUTE_POINTS], all = 0.0, gone;
    size_t i, n = 0;
    *back = 0;
    if (pose == NULL)
        return 0;
    for (i = 0; i < r->npoint; i++) {
        if (i > 0)
            all += sbx_dist_ft(pt_of(&r->point[i - 1u]), pt_of(&r->point[i]));
        at[i] = all;
    }
    gone = (double)a->way_ft + (t->s->paused ? 0.0 : pose->gs_kt * pose->age * NM / 3600.0);
    gone = r->length_ft > 0 ? gone * all / (double)r->length_ft : gone;
    p[n++] = pose->at;
    for (i = 0; i < r->npoint; i++) {
        if (at[i] <= gone + 5.0)
            continue;
        p[n] = pt_of(&r->point[i]);
        if (i <= r->back && r->back > 0)
            *back = n;
        n++;
    }
    return n;
}

/* Where the aircraft selected was told to go: what is left of the way it is on, and the one after that. planned: another one is being
 * put together, or was just sent: what that will replace fades. */
static void draw_told(ctl *t, int planned)
{
    static sbx_pt p[V2_SBX_ROUTE_POINTS + 1u];
    const v2_sbx_aircraft *a = ctl_sel(t);
    const ctl_gone *g = gone_of(t, t->sel);
    const v2_sbx_route *r = sbxc_route(sbw_box(t->w), t->sel), *then = sbxc_route_then(sbw_box(t->w), t->sel);
    size_t i, n, back;
    int push, look;
    if (a == NULL)
        return;
    push = r != NULL && (r->push || (r->back > 0 && r->back + 1u == r->npoint)); /* an older server does not say so */
    planned |= g != NULL && (g->done <= 0.0 || t->f->now - g->done < OWN_S);
    look = planned && then == NULL && !push ? LOOK_FADES : LOOK_NOW;
    if (then != NULL) {
        for (i = 0; i < then->nthen; i++)
            p[i] = pt_of(&then->then[i]);
        draw_line(t, p, then->nthen, then->then_back, planned ? LOOK_FADES : LOOK_LATER, NAV_GIVEN);
        way_end(t, p[then->nthen - 1u], ctl_nav_mix(NAV_GIVEN, C_PAVED, LOOK[planned ? LOOK_FADES : LOOK_LATER].tone));
        if (!planned)
            draw_holds(t, then->then_hold, then->nthen_hold, then->then, then->nthen, ~0u, 48u);
    }
    if (r != NULL && (n = left_of(t, r, a, p, &back)) >= 2u) {
        struct nk_color col = ctl_nav_mix(NAV_GIVEN, C_PAVED, LOOK[look].tone);
        draw_line(t, p, n, back, look, NAV_GIVEN);
        if (push)
            push_end(t, p[n - 1u], back + 1u < n ? sbx_bearing(p[n - 2u], p[n - 1u]) : sbx_bearing(p[n - 1u], p[n - 2u]), col);
        else if (then == NULL)
            way_end(t, p[n - 1u], col);
        if (look == LOOK_NOW)
            draw_holds(t, r->hold, r->nhold, r->point, r->npoint, a->way_held, 32u);
    }
    if (g == NULL)
        return;
    look = planned ? LOOK_PLANNED : LOOK_LATER; /* done, and the server does not say where that leads: an older one */
    draw_line(t, g->way.pt, g->way.npt, g->way.back, look, planned ? NAV_LOOKED : NAV_GIVEN);
    if (g->push)
        push_end(t, g->way.pt[g->way.npt - 1u], g->way.nose, planned ? NAV_LOOKED : NAV_GIVEN);
    else
        way_end(t, g->way.pt[g->way.npt - 1u], planned ? NAV_LOOKED : NAV_GIVEN);
    way_holds(t, &g->way, 64u);
}

/* The points in the line, and the places that were clicked, which can be dragged. */
static void draw_points(ctl *t)
{
    const char *p = ctl_way_line(t) + 4;
    int i, clicked = strcmp(t->route.line, ctl_way_line(t)) == 0 && t->ways != NULL;
    sbx_pt at;
    if (t->pen && t->held == HELD_AIRCRAFT) /* it is drawn anew: they go */
        return;
    for (;;) {
        size_t n;
        p += strspn(p, " ");
        n = strcspn(p, " ");
        if (n == 0)
            break;
        if (sbr_is_point(p, n, &at))
            sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, at), SBC_DOT, 3.0f, 0.0f, nk_rgb(255, 255, 255));
        p += n;
    }
    for (i = 0; clicked && i < t->route.n; i++)
        if (sbr_mark(t->ways, &t->route, i, &at)) {
            sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, at), SBC_DOT, 5.5f, 0.0f, C_PAVED);
            sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, at), SBC_RING, 5.5f, 2.0f, NAV_LOOKED);
        }
}

/* The point of a way nearest to a place, about as far along it. */
static size_t near_on(const ctl *t, const sbx_route *w, sbx_pt at, double along)
{
    sbv_xy p = sbc_xy(t->c, at), was = sbc_xy(t->c, w->pt[0]);
    double best = 1e30, s = 0.0;
    size_t i, k = 0;
    for (i = 0; i < w->npt; i++) {
        sbv_xy q = sbc_xy(t->c, w->pt[i]);
        double d;
        s += hypot(q.x - was.x, q.y - was.y);
        d = 4.0 * hypot(q.x - p.x, q.y - p.y) + fabs(s - along) * 0.2;
        was = q;
        if (d < best) {
            best = d;
            k = i;
        }
    }
    return k;
}

/* The way of the line. next: what a click would make of it: what that leaves out is faint. */
static void draw_way(ctl *t, const sbr_piece *next)
{
    size_t i, cut = t->plan.npt, back = t->plan.back;
    draw_points(t); /* where it holds short is over them */
    if (t->planned != 1 || t->plan.npt == 0)
        return;
    if (next != NULL && next->npt > 0) {
        double s = 0.0;
        for (i = 1; i <= next->from; i++)
            s += sbx_dist_ft(next->pt[i - 1u], next->pt[i]);
        cut = next->from == 0 ? 1u : near_on(t, &t->plan, next->pt[next->from], s) + 1u;
    }
    if (cut < t->plan.npt)
        draw_line(t, t->plan.pt + cut - 1u, t->plan.npt - cut + 1u, back + 1u > cut ? back + 1u - cut : 0, LOOK_FADES, NAV_LOOKED);
    draw_line(t, t->plan.pt, cut, back, LOOK_PLANNED, NAV_LOOKED);
    if (cut == t->plan.npt && ctl_pushing(t))
        push_end(t, t->plan.pt[t->plan.npt - 1u], t->plan.nose, NAV_LOOKED);
    else if (cut == t->plan.npt)
        way_end(t, t->plan.pt[t->plan.npt - 1u], NAV_LOOKED);
    way_holds(t, &t->plan, 1u);
}

/* What is not in the line yet: from there to the mouse, and no farther. */
static void draw_next(ctl *t, const sbr_piece *w)
{
    draw_line(t, w->pt + w->from, w->npt - w->from, w->back > w->from ? w->back - w->from : 0, LOOK_NEXT, C_NEXT);
    if (ctl_pushing(t)) {
        push_end(t, w->pt[w->npt - 1u], w->nose, C_NEXT);
        return;
    }
    sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, w->pt[w->npt - 1u]), SBC_RING, 4.5f, 2.0f, C_NEXT);
}

/* A ring about a stand, holding point or place that the mouse is on. */
void ctl_ring(ctl *t, sbx_pt at, float size, struct nk_color col)
{
    sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, at), SBC_RING, size, 2.5f, col);
}

/* A note beside the mouse: what a click does. Not on the label that the mouse is on: that would go from under it. */
void ctl_beside(ctl *t, const char *z, struct nk_color col)
{
    sbc_mouse m = sbc_mouse_of(t->c);
    const sbv_view *v = sbc_view(t->c);
    const struct nk_user_font *f = t->f->f->ui;
    const uint64_t on = sbc_tag_at(t->c, m.x, m.y);
    float w = gw_text_w(f, z) + 16.0f, down = m.y + 18.0f, up = m.y - 32.0f;
    struct nk_rect r;
    int i;
    for (; on != 0 && sbc_tag_at(t->c, m.x, down - 3.0f) == on; down += 3.0f) {}
    for (; on != 0 && sbc_tag_at(t->c, m.x, up + 26.0f) == on; up -= 3.0f) {}
    for (i = 0; i < 32; i++) { /* below it at the right, or where there is room: not under the banner, a button, the scale or a list */
        const float by = 12.0f * (float)(i / 4);
        r = nk_rect(i & 1 ? m.x - w - 8.0f : m.x + 16.0f, i & 2 ? up - by : down + by, w, 23.0f);
        if (r.x >= v->x && r.x + w <= v->x + v->w && r.y >= v->y && r.y + 24.0f <= v->y + v->h && !sbc_covered(t->c, r))
            break;
    }
    if (i == 32) { /* a very small map */
        r = nk_rect(m.x + 16.0f + w > v->x + v->w ? m.x - w - 8.0f : m.x + 16.0f, down + 24.0f > v->y + v->h ? up : down, w, 23.0f);
        r.x = r.x < v->x ? v->x : r.x;
    }
    sbc_avoid(t->c, r);
    sbc_fill(t->c, SBC_TOP, r, 4.0f, nk_rgba(12, 16, 22, 235));
    sbc_text(t->c, SBC_TOP, r.x + 8.0f, r.y + 4.0f, z, f, col);
}

int ctl_way_back(ctl *t)
{
    if (strcmp(t->route.line, ctl_way_line(t)) != 0 || t->ways == NULL || ways_of(t) == NULL || t->route.x == NULL || sbr_undo(t->ways, &t->route) != 0)
        return 0;
    put_route(t, 0, NULL);
    return 1;
}

/* The last place of the way was not meant. */
static void take_back(ctl *t)
{
    char line[sizeof t->line];
    const size_t least = sct_way_at(t->line) + 5u;
    size_t n;
    if (ctl_way_back(t))
        return;
    gw_copy(line, sizeof line, t->line);
    for (n = strlen(line); n > least && line[n - 1u] == ' '; n--) {}
    for (; n > least && line[n - 1u] != ' '; n--) {}
    line[n] = '\0';
    ctl_write(t, line);
}

/* So near to a taxiway the mouse is on it: more units the nearer the map is. */
static double reach_of(const ctl *t) { return fmax(16.0, 45.0 * sbc_view(t->c)->ppf); }

static double off_mouse(const ctl *t, const sbc_mouse *m, sbx_pt at)
{
    double x, y;
    sbv_screen(sbc_view(t->c), sbc_xy(t->c, at), &x, &y);
    return hypot(x - (double)m->x, y - (double)m->y);
}

/* The place that was clicked under the mouse, the last one first, or -1. */
static int mark_at(const ctl *t, const sbc_mouse *m)
{
    sbx_pt at;
    int i;
    for (i = t->route.n - 1; i >= 0; i--)
        if (sbr_mark(t->ways, &t->route, i, &at) && off_mouse(t, m, at) < 8.0)
            return i;
    return -1;
}

/* What a piece of a way is, in words. */
static void piece_text(const sbr_piece *w, int kind, char *z, size_t cap)
{
    int feet = (int)(w->ft + 0.5), less = (int)(w->less_ft + 0.5);
    const char *via = w->names;
    if (w->to[0] != '\0' && kind != SBX_HOLD) {
        int stand = kind == SBX_PARKING;
        if (via[0] != '\0')
            (void)text_snprintf(z, cap, stand ? T(gui_sweatbox_map_add_way_stand) : T(gui_sweatbox_map_add_way_runway), via, w->to, feet);
        else
            (void)text_snprintf(z, cap, stand ? T(gui_sweatbox_map_add_way_only_stand) : T(gui_sweatbox_map_add_way_only_runway), w->to, feet);
    } else if (less > 0 && feet == 0)
        (void)text_snprintf(z, cap, T(gui_sweatbox_map_add_way_less), less);
    else if (via[0] != '\0')
        (void)text_snprintf(z, cap, T(gui_sweatbox_map_add_way), via, feet);
    else
        (void)text_snprintf(z, cap, T(gui_sweatbox_map_add_way_bare), feet);
}

/* The same for the heading at the end of a push back. */
static void nose_text(const ctl *t, int surface, int hdg, char *z, size_t cap)
{
    if (surface >= 0 && t->route.n == 0)
        (void)text_snprintf(z, cap, T(gui_sweatbox_map_click_push_facing), sel_apt(t)->s[surface].name, hdg);
    else
        (void)text_snprintf(z, cap, T(gui_sweatbox_map_push_nose), hdg);
}

/* What the mouse is on, for a route: 1, or 0: nothing, or (point) exactly that point. drawn: what is drawn there, for a hand that takes
 * hold of it. Else what a route leads to: on the pavement of a runway that is the runway, also where the line of a taxiway leads over it,
 * or the aircraft would stop across the runway instead of lining up. Only on the one that it lands on that line is a way off it. */
static int taxi_at(ctl *t, const sbc_mouse *m, int point, int drawn, sbr_place *p)
{
    sbc_hit h;
    const sbx_surface *s;
    int rw;
    p->surface = SBR_POINT;
    p->at = sbc_pt(t->c, m->at);
    if (point || !sbc_pick_of(t->c, sel_home(t), m->x, m->y, reach_of(t), ctl_pushing(t) ? SBC_ON_TAXIWAY : SBC_ON_ANY, &h))
        return 0;
    *p = place_of(t, &h);
    if (h.on == SBC_ON_TAXIWAY && !drawn && !ctl_pushing(t)) {
        rw = sct_runway_at(sel_apt(t), sbc_pt(t->c, m->at));
        rw = rw >= 0 ? rw : sct_runway_at(sel_apt(t), p->at);
        if (rw >= 0 && !sbr_lands_on(&t->route, sel_apt(t)->s[rw].name)) {
            h.on = SBC_ON_RUNWAY;
            h.surface = p->surface = rw;
            h.point = -1;
        }
    }
    if (h.on != SBC_ON_RUNWAY)
        return 1;
    s = &sel_apt(t)->s[h.surface];
    if (h.point == 0 || h.point + 1 == (int)s->npt) /* on the number of that end, or on the end itself */
        p->at = s->pt[h.point];
    else
        p->at = s->pt[sct_end_meant(ctl_in_use(t, sel_home(t), NULL), s, sbc_pt(t->c, m->at)) ? s->npt - 1u : 0u];
    return 1;
}

/* Is the mouse on the symbol of the aircraft, and not on something else that is nearer to it? */
static int on_aircraft(ctl *t, const sbc_mouse *m)
{
    const ctl_pose *me = ctl_pose_of(t, t->sel);
    double off = me != NULL ? off_mouse(t, m, me->at) : 1e9;
    sbr_place p;
    if (off < 5.0 || off >= 12.0)
        return off < 5.0;
    return mark_at(t, m) < 0 && (!taxi_at(t, m, 0, 0, &p) || (sel_apt(t)->s[p.surface].kind != SBX_RUNWAY && off_mouse(t, m, p.at) > off - 2.0));
}

/* The mouse went down here. On the aircraft, a taxiway or a place of the route it draws or moves when it is dragged; anywhere
 * else it moves the map. */
static void taxi_press(ctl *t, const sbc_mouse *m)
{
    const ctl_pose *me = ctl_pose_of(t, t->sel);
    int i = mark_at(t, m);
    sbr_place p;
    t->held = HELD_NOTHING;
    if (i >= 0) {
        int last = i + 1 == t->route.n && taxi_at(t, m, 0, 1, &p) && sel_apt(t)->s[p.surface].kind == SBX_TAXIWAY;
        t->held = last ? HELD_END : HELD_MARK + i;
    } else if (me != NULL && off_mouse(t, m, me->at) < 12.0)
        t->held = HELD_AIRCRAFT;
    else if (taxi_at(t, m, 0, 1, &p) && sel_apt(t)->s[p.surface].kind == SBX_TAXIWAY)
        t->held = HELD_TAXIWAY;
    if (t->held != HELD_NOTHING)
        sbc_grab(t->c);
}

/* The button is held, and was moved: 1. */
static int taxi_drag(ctl *t, const sbc_mouse *m)
{
    sbr_place p, from;
    sbr_piece w;
    char z[200];
    int on, kind, mark = t->held - HELD_MARK, bad, push = ctl_pushing(t), hdg = 0;
    if (!(m->drag && m->moved) && !m->drop) {
        if (t->pen)
            sbr_pen_cancel(&t->route);
        t->pen = 0;
        return 0;
    }
    if (t->held == HELD_NOTHING)
        return 0;
    on = taxi_at(t, m, 0, 0, &p);
    kind = on ? (int)sel_apt(t)->s[p.surface].kind : 0;
    if (mark >= 0) { /* a place goes somewhere else */
        bad = !on || sbr_move_try(t->ways, &t->route, mark, &p, &w) != 0;
        draw_way(t, bad ? NULL : &w);
        if (bad)
            ctl_beside(t, push ? T(gui_sweatbox_map_drag_no_taxiway) : T(gui_sweatbox_map_drag_nowhere), GW_WARN);
        else {
            draw_next(t, &w);
            piece_text(&w, kind, z, sizeof z);
            ctl_beside(t, z, GW_TEXT);
        }
        if (m->drop) {
            t->held = 0;
            if (!bad)
                put_route(t, sbr_move(t->ways, &t->route, mark, &p), name_of(t, &p));
        }
        return 1;
    }
    if (push && t->held == HELD_END) { /* the nose turns to where it is dragged */
        int why = sbr_nose_try(t->ways, &t->route, sbc_pt(t->c, m->at), -1, &w, &hdg);
        draw_way(t, why == 0 ? &w : NULL);
        if (why == 0) {
            draw_next(t, &w);
            nose_text(t, -1, hdg, z, sizeof z);
        } else
            why_not(t, why, NULL, z, sizeof z);
        ctl_beside(t, z, why == 0 ? GW_TEXT : GW_WARN);
        if (m->drop) {
            t->held = 0;
            put_route(t, sbr_nose(t->ways, &t->route, sbc_pt(t->c, m->at), -1), NULL);
        }
        return 1;
    }
    if (!t->pen) {
        sbc_hit h;
        from.surface = SBR_POINT;
        if (t->held == HELD_TAXIWAY && sbc_pick_of(t->c, sel_home(t), m->from_x, m->from_y, reach_of(t), SBC_ON_TAXIWAY, &h))
            from = place_of(t, &h);
        if (sbr_pen_down(t->ways, &t->route, from.surface == SBR_POINT ? NULL : &from, t->held == HELD_AIRCRAFT) != 0) {
            put_route(t, SBR_NO_WAY, name_of(t, &from));
            t->held = 0;
            return 1;
        }
        t->pen = 1;
    }
    sbr_pen_to(t->ways, &t->route, sbc_pt(t->c, m->at), fmax(16.0 / sbc_view(t->c)->ppf, 60.0));
    bad = sbr_pen_shown(t->ways, &t->route, &w) != 0;
    draw_way(t, bad ? NULL : &w);
    on = on && kind != SBX_TAXIWAY && kind != SBX_HOLD; /* let go on a runway or stand, it goes there */
    if (!bad) {
        draw_next(t, &w);
        if (on)
            gw_copy(w.to, sizeof w.to, kind == SBX_RUNWAY ? end_name(t, &p) : sel_apt(t)->s[p.surface].name);
        piece_text(&w, kind, z, sizeof z);
        ctl_beside(t, z, GW_TEXT);
    }
    if (on && kind == SBX_PARKING)
        ctl_ring(t, p.at, 11.0f, GW_ACCENT);
    if (m->drop) {
        int why = sbr_pen_up(t->ways, &t->route, on ? &p : NULL);
        t->held = t->pen = 0;
        if (why != SBR_NOTHING)
            put_route(t, why, on ? name_of(t, &p) : NULL);
    }
    return 1;
}

/* What a click there would add is worked out when the mouse gets there, and exactly once it rests. */
static void look_ahead(ctl *t, const sbr_place *p)
{
    if (t->seen_is == 0 || p->surface != t->seen.surface || p->at.lat != t->seen.at.lat || p->at.lon != t->seen.at.lon) {
        const v2_sbx_aircraft *a = ctl_sel(t);
        t->seen = *p;
        t->seen_at = t->f->now;
        t->nose = a != NULL && sbr_by_nose(t->ways, &t->route, p, fmax(0.6 * length_ft(a), 14.0 / sbc_view(t->c)->ppf));
        if (t->nose) {
            t->seen_is = sbr_nose_try(t->ways, &t->route, p->at, p->surface, &t->ahead, &t->nose_hdg);
            t->seen_is = t->seen_is == 0 ? 2 : t->seen_is;
        } else
            t->seen_is = sbr_try(t->ways, &t->route, p, &t->ahead) == 0 ? 1 : SBR_NO_WAY;
    }
    if (t->seen_is == 1 && t->f->now - t->seen_at > REST_S) {
        t->seen_is = sbr_settle(t->ways, &t->route, p, &t->ahead);
        t->seen_is = t->seen_is == 0 ? 2 : t->seen_is;
    }
    if (t->seen_is == 1)
        t->moving = 1;
}

/* A taxi route, and a push back, which goes over taxiways alone and has a nose at its end. */
static void taxi_mode(ctl *t)
{
    sbc_mouse m = sbc_mouse_of(t->c);
    sbr_place p;
    char z[200];
    int point, on, kind, mark, push = ctl_pushing(t);
    draw_told(t, 1);
    if (sel_apt(t) == NULL || ready_route(t) != 0) {
        draw_way(t, NULL);
        return;
    }
    point = !push && m.shift;
    if (m.press && !point)
        taxi_press(t, &m);
    if (taxi_drag(t, &m)) {
        return;
    }
    if (!m.over || (m.moved && !m.click)) { /* the map is moved */
        draw_way(t, NULL);
        return;
    }
    if (m.click && m.twice && t->click_ok && t->planned == 1) { /* the first of the two put it into the route */
        draw_way(t, NULL);
        t->click_ok = 0;
        ctl_send_line(t);
        return;
    }
    if (!point && !m.menu && on_aircraft(t, &m)) { /* not the stand under it, nor the taxiway */
        draw_way(t, NULL);
        return;
    }
    mark = point ? -1 : mark_at(t, &m);
    if (mark >= 0 && mark + 1 == t->route.n && m.click) { /* it ends there already */
        draw_way(t, NULL);
        t->click_ok = 1;
        return;
    }
    if (mark >= 0 && !m.click && !m.menu) {
        sbx_pt at;
        draw_way(t, NULL);
        if (sbr_mark(t->ways, &t->route, mark, &at))
            ctl_ring(t, at, 9.0f, GW_ACCENT);
        if (t->on_mark != mark + 1) {
            t->on_mark = mark + 1;
            t->mark_at = t->f->now;
        }
        if (t->f->now - t->mark_at < TIP_S) /* not right after a click: it would be over the way */
            t->moving = 1;
        else
            ctl_beside(t, mark + 1 < t->route.n ? T(gui_sweatbox_map_mark) : push ? T(gui_sweatbox_map_push_last) : T(gui_sweatbox_map_mark_last), GW_TEXT);
        return;
    }
    t->on_mark = 0;
    on = taxi_at(t, &m, point, 0, &p);
    kind = on ? (int)sel_apt(t)->s[p.surface].kind : 0;
    if (m.menu) { /* on a taxiway, runway or holding point: hold short of it; on anything else: that was not meant */
        draw_way(t, NULL);
        if (mark >= 0 || !on || kind == SBX_PARKING || push)
            take_back(t);
        else
            taxi_hold(t, kind == SBX_RUNWAY ? used_name(t, &p) : sel_apt(t)->s[p.surface].name);
        return;
    }
    if (push && !on && !sbr_by_nose(t->ways, &t->route, &p, 0.0)) { /* beside a taxiway, and not clearly before or behind the aircraft */
        draw_way(t, NULL);
        ctl_beside(t, T(gui_sweatbox_map_push_no_taxiway), GW_WARN);
        return;
    }
    look_ahead(t, &p);
    draw_way(t, t->seen_is > 0 ? &t->ahead : NULL);
    if (t->seen_is > 0)
        draw_next(t, &t->ahead);
    if (kind == SBX_PARKING || kind == SBX_HOLD)
        ctl_ring(t, sel_apt(t)->s[p.surface].pt[0], 11.0f, GW_ACCENT);
    if (t->seen_is < 0)
        why_not(t, t->seen_is, on ? name_of(t, &p) : NULL, z, sizeof z);
    else if (!on)
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_click_point), (int)(t->ahead.ft + 0.5));
    else if (t->nose)
        nose_text(t, p.surface, t->nose_hdg, z, sizeof z);
    else
        piece_text(&t->ahead, kind, z, sizeof z);
    ctl_beside(t, z, t->seen_is < 0 ? GW_WARN : GW_TEXT);
    if (m.click && t->nose) {
        int why = sbr_nose(t->ways, &t->route, p.at, p.surface);
        put_route(t, why, NULL);
        t->click_ok = why == 0;
    } else if (m.click)
        taxi_click(t, &p);
}

/* A command with the name of something of the airport, as it would be typed. */
static void put_name(ctl *t, const char *cmd, const char *name)
{
    char line[64];
    gm_str o;
    gm_str_init(&o, line, sizeof line);
    gm_str_puts(&o, cmd);
    for (; *name != '\0'; name++)
        gm_str_putc(&o, (char)(*name >= 'A' && *name <= 'Z' ? *name - 'A' + 'a' : *name));
    ctl_write(t, line);
}

/* Leaving the runway: a click on the taxiway says where. Those that it can take have a small ring where they leave the runway. */
#define EXITS_SEEN 64
static void exit_mode(ctl *t)
{
    sbc_mouse m = sbc_mouse_of(t->c);
    sct_exit e[EXITS_SEEN];
    const sct_exit *on = NULL;
    const sbx_apt *d = sel_apt(t);
    const char *name;
    double least = 14.0;
    size_t n, i;
    sbc_hit h;
    if (d == NULL)
        return;
    n = sct_exits(d, ctl_wind_at(t, ctl_airport_of(t, ctl_sel(t))), ctl_sel(t), e, EXITS_SEEN);
    for (i = 0; i < n; i++) {
        const sbv_xy at = sbc_xy(t->c, e[i].at);
        const double off = off_mouse(t, &m, e[i].at);
        double x, y;
        sbv_screen(sbc_view(t->c), at, &x, &y);
        sbc_avoid(t->c, nk_rect((float)x - 6.0f, (float)y - 6.0f, 12.0f, 12.0f));
        sbc_symbol(t->c, SBC_OVER, at, SBC_DOT, 4.5f, 0.0f, nk_rgb(12, 20, 32));
        sbc_symbol(t->c, SBC_OVER, at, SBC_RING, 4.5f, 2.0f, NAV_LOOKED);
        if (m.over && off < least) {
            least = off;
            on = &e[i];
        }
    }
    if (!m.over)
        return;
    if (on != NULL) {
        h.surface = (int)on->surface;
        h.at = sbc_xy(t->c, on->at);
    } else if (!sbc_pick_of(t->c, sel_home(t), m.x, m.y, 24.0, SBC_ON_TAXIWAY, &h) || !sct_meets(d, (size_t)h.surface, ctl_sel(t)->runway))
        return;
    name = d->s[h.surface].name;
    sbc_symbol(t->c, SBC_OVER, h.at, SBC_RING, 9.0f, 2.5f, GW_ACCENT);
    ctl_beside(t, name, GW_TEXT);
    if (m.click) {
        char z[SBX_NAME_MAX + 4];
        gw_copy(z, sizeof z, name);
        if (on != NULL && on->both)
            gw_copy(z + strlen(z), sizeof z - strlen(z), on->side < 0 ? " l" : " r");
        put_name(t, "exit ", z);
    }
}

/* What it may cross: a runway, a taxiway or a holding point. */
static void cross_mode(ctl *t)
{
    sbc_mouse m = sbc_mouse_of(t->c);
    const char *name;
    char z[96];
    sbc_hit h;
    sbr_place p;
    if (!m.over || sel_apt(t) == NULL || !sbc_pick_of(t->c, sel_home(t), m.x, m.y, 24.0, SBC_ON_RUNWAY | SBC_ON_TAXIWAY | SBC_ON_HOLD, &h))
        return;
    p = place_of(t, &h);
    name = h.on == SBC_ON_RUNWAY ? used_name(t, &p) : sel_apt(t)->s[h.surface].name;
    if (name[0] == '\0')
        return;
    sbc_symbol(t->c, SBC_OVER, h.at, SBC_RING, 9.0f, 2.5f, GW_ACCENT);
    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_click_cross), name);
    ctl_beside(t, z, GW_TEXT);
    if (m.click)
        put_name(t, "cross ", name);
}

/* ---- another aircraft in the line ---------------------------------------------------------------- */

#define TWICE_S 0.4 /* as on the map: two clicks in this time send */

/* It is the one that the line names now: its callsign takes the place of the one before. A second click at once sends that. */
static void name_it(ctl *t, uint64_t ac)
{
    const v2_sbx_aircraft *a = sbxc_aircraft(sbw_box(t->w), ac);
    char line[sizeof t->line], cs[sizeof a->callsign];
    sct_other o;
    size_t i;
    sct_names_other(t->line, &o);
    if (a == NULL || o.what == SCT_NO_OTHER || !can_be_meant(t, a))
        return;
    if (t->other_ac == ac && t->f->now - t->other_at < TWICE_S) {
        t->other_at = -10.0;
        ctl_send_line(t);
        return;
    }
    for (i = 0; a->callsign[i] != '\0'; i++) /* as it would be typed */
        cs[i] = (char)(a->callsign[i] >= 'A' && a->callsign[i] <= 'Z' ? a->callsign[i] - 'A' + 'a' : a->callsign[i]);
    cs[i] = '\0';
    gw_copy(line, sizeof line, t->line);
    if (o.at > 0 && line[o.at - 1u] != ' ' && o.at + 1u < sizeof line)
        line[o.at++] = ' ';
    gw_copy(line + o.at, sizeof line - o.at, cs);
    ctl_write(t, line);
    t->other_ac = ac;
    t->other_at = t->f->now;
}

void ctl_pick(ctl *t, uint64_t ac)
{
    if (ctl_map_mode(t) == MAP_OTHER)
        name_it(t, ac);
    else {
        ctl_select(t, ac, 0);
        t->bring = BRING_MIDDLE;
    }
}

void ctl_row_over(ctl *t, const v2_sbx_aircraft *a, struct nk_rect r)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    if (!t->naming)
        return;
    if (a->session == t->other_ac)
        nk_stroke_rect(cv, nk_rect(r.x + 1.0f, r.y + 1.0f, r.w - 2.0f, r.h - 2.0f), 4.0f, 1.5f, NAV_LOOKED);
    else if (a->session != t->sel && !can_be_meant(t, a))
        nk_fill_rect(cv, r, 0.0f, nk_rgba(GW_BG.r, GW_BG.g, GW_BG.b, 150));
}

/* Whom the line names, for this frame. */
static void look_at_other(ctl *t, int mode)
{
    const v2_sbx_aircraft *a = NULL;
    sct_other o;
    t->naming = mode == MAP_OTHER;
    t->act->follows = 0;
    if (t->naming && ctl_naming(t) == SCT_FOLLOWS && !ctl_sel(t)->on_ground) {
        ctl_seen(t, ctl_sel(t), &t->act->seen);
        t->act->follows = 1;
    }
    if (t->naming || ctl_way_line(t) != t->line) {
        sct_names_other(t->line, &o);
        a = sct_other_of(t->v, t->line, &o);
    }
    t->other_ac = a != NULL && a->session != t->sel ? a->session : 0;
}

/* under: what the mouse is on, n of them. Returns the one that a click takes. */
static uint64_t other_mode(ctl *t, const sbc_mouse *m, const uint64_t *under, int n)
{
    const int how = ctl_naming(t);
    uint64_t could[UNDER_MAX], ac;
    const v2_sbx_aircraft *a;
    char z[96];
    int i, k = 0;
    for (i = 0; i < n; i++)
        if ((a = sbxc_aircraft(sbw_box(t->w), under[i])) != NULL && can_be_meant(t, a))
            could[k++] = under[i];
    ac = m->click && m->twice && t->click_ok ? t->other_ac : click_takes(t, t->other_ac, m->x, m->y, could, k);
    if (m->click)
        t->click_ok = ac != 0;
    if (ac == 0 || (a = sbxc_aircraft(sbw_box(t->w), ac)) == NULL)
        return 0;
    if (how == SCT_GIVES_WAY)
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_click_gives_way), a->callsign);
    else if (how == SCT_FOLLOWS)
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_click_follows), a->callsign);
    else
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_click_behind), a->callsign);
    ctl_beside(t, z, GW_TEXT);
    if (m->click) {
        name_it(t, ac);
        t->click_ac = ac;
        t->click_x = m->x;
        t->click_y = m->y;
    }
    return ac;
}

/* ---- new aircraft ------------------------------------------------------------------------------ */

static void add_at(ctl *t, const char *icao, const char *where, const char *label)
{
    char line[80];
    sbc_mouse m = sbc_mouse_of(t->c);
    ctl_beside(t, label, GW_TEXT);
    if (!m.click)
        return;
    ctl_add_line(t, icao, where, line, sizeof line);
    if (t->can)
        ctl_say(t, 0, line);
}

static void half_miles(gm_str *s, double nm)
{
    double v = floor(nm * 2.0 + 0.5) / 2.0;
    v = v < 1.0 ? 1.0 : v; /* `add` takes no less */
    gm_str_fixed(s, v, v == floor(v) ? 0 : 1);
}

static void add_mode(ctl *t)
{
    sbc_mouse m = sbc_mouse_of(t->c);
    char where[64], z[200], miles[24];
    gm_str s, q;
    size_t i;
    const sbx_apt *d = t->apt; /* at the airport of the form, and on a stand of any */
    sbx_pt mid;
    sbv_xy c;
    if (d == NULL)
        return;
    if (t->add_how == ADD_ROUTE) { /* a click only says where; the form adds it */
        ctl_along_click(t);
        return;
    }
    gm_str_init(&s, where, sizeof where);
    gm_str_init(&q, miles, sizeof miles);
    if (t->add_how == ADD_STAND) {
        sbc_hit h;
        if (!m.over || !sbc_pick(t->c, m.x, m.y, 40.0, SBC_ON_STAND, &h))
            return;
        d = sbc_apt(t->c, h.icao);
        ctl_ring(t, d->s[h.surface].pt[0], 11.0f, GW_ACCENT);
        gm_str_putc(&s, '@');
        gm_str_puts(&s, d->s[h.surface].name);
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_add_stand), d->s[h.surface].name);
        add_at(t, h.icao, where, z);
        return;
    }
    if (t->add_how == ADD_FINAL) {
        double best = 70.0, nm = 0.0;
        char end[SBX_NAME_MAX + 1] = "";
        sbv_xy at = {0, 0};
        for (i = 0; i < d->ns; i++) {
            const sbx_surface *r = &d->s[i];
            int e;
            for (e = 0; r->kind == SBX_RUNWAY && r->npt > 1u && e < 2; e++) {
                sbv_xy a = sbc_xy(t->c, r->pt[e ? r->npt - 1u : 0]), b = sbc_xy(t->c, r->pt[e ? 0 : r->npt - 1u]), p[2], tick[2];
                double len = hypot(a.x - b.x, a.y - b.y), ux, uy, off, u;
                int k;
                if (len < 1.0)
                    continue;
                ux = (a.x - b.x) / len;
                uy = (a.y - b.y) / len;
                p[0] = a;
                p[1].x = a.x + FINAL_NM * NM * ux;
                p[1].y = a.y + FINAL_NM * NM * uy;
                sbc_line(t->c, SBC_LINES, p, 2, 1.0f, 6.0f, nk_rgba(86, 166, 255, 110));
                for (k = 1; k <= (int)FINAL_NM; k++) {
                    double half = (k % 5 ? 700.0 : 1500.0);
                    half = half * sbc_view(t->c)->ppf < 3.0 ? 3.0 / sbc_view(t->c)->ppf : half;
                    if (k % 5 != 0 && NM * sbc_view(t->c)->ppf < 6.0)
                        continue;
                    tick[0].x = a.x + k * NM * ux - half * uy;
                    tick[0].y = a.y + k * NM * uy + half * ux;
                    tick[1].x = a.x + k * NM * ux + half * uy;
                    tick[1].y = a.y + k * NM * uy - half * ux;
                    sbc_line(t->c, SBC_LINES, tick, 2, 1.0f, 0.0f, nk_rgba(86, 166, 255, 150));
                }
                off = sbv_dist(m.at, p[0], p[1], &u) * sbc_view(t->c)->ppf;
                if (!m.over || off >= best || u <= 0.0)
                    continue;
                best = off;
                nm = floor(u * FINAL_NM * 2.0 + 0.5) / 2.0;
                nm = nm < 1.0 ? 1.0 : nm; /* `add` takes no less */
                at.x = a.x + nm * NM * ux;
                at.y = a.y + nm * NM * uy;
                gw_copy(end, sizeof end, e ? r->name2 : r->name);
            }
        }
        if (end[0] == '\0')
            return;
        sbc_symbol(t->c, SBC_OVER, at, SBC_RING, 8.0f, 2.0f, GW_ACCENT);
        gm_str_puts(&s, end);
        gm_str_putc(&s, ' ');
        half_miles(&s, nm);
        half_miles(&q, nm);
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_add_final), miles, end);
        add_at(t, t->icao, where, z);
        return;
    }
    if (sbx_apt_centre(d, &mid) != 0)
        return;
    c = sbc_xy(t->c, mid);
    for (i = 1; i <= 6; i++)
        sbc_circle(t->c, SBC_LINES, c, 5.0 * (double)i * NM, 1.0f, 5.0f, nk_rgba(86, 166, 255, 90));
    if (m.over) {
        sbx_pt p = sbc_pt(t->c, m.at);
        double nm = gm_dist_nm(mid.lat, mid.lon, p.lat, p.lon), brg = gm_bearing_deg(mid.lat, mid.lon, p.lat, p.lon) + d->magvar;
        int alt = 0;
        uint64_t b;
        sbv_xy l[2];
        brg = fmod(brg + 720.0, 360.0);
        b = (uint64_t)(brg + 0.5) % 360u;
        b = b == 0 ? 360u : b;
        l[0] = c;
        l[1] = m.at;
        sbc_line(t->c, SBC_LINES, l, 2, 1.0f, 0.0f, nk_rgba(86, 166, 255, 150));
        if (slice_to_int(slice_cstr(t->add_alt), 0, 60000, &alt) != 0) {
            ctl_beside(t, T(gui_sweatbox_map_add_no_altitude), GW_WARN);
            return;
        }
        gm_str_putc(&s, '-');
        gm_str_zpad(&s, b, 3);
        gm_str_putc(&s, ' ');
        half_miles(&s, nm);
        gm_str_putc(&s, ' ');
        gm_str_zpad(&s, (uint64_t)alt, 1);
        half_miles(&q, nm);
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_add_in), miles, (int)b, alt);
        add_at(t, t->icao, where, z);
    }
}

/* ---- the map ------------------------------------------------------------------------------------ */

/* The buttons at the corner: what is seen, and the layers. */
enum { TOOL_AIRPORT = 0, TOOL_ALL, TOOL_LAYERS, TOOLS };
#define TOOL_H 26.0f

static struct nk_rect tool_at(const ctl *t, struct nk_rect map, int which) /* < 0: all of them */
{
    static const text_ref name[TOOLS] = {TR(gui_sweatbox_map_fit_airport), TR(gui_sweatbox_map_fit_all), TR(gui_sweatbox_navigation_layers)};
    const struct nk_rect brief = ctl_briefing_at(t, map);
    float each = 0.0f, all, x;
    int i;
    for (i = 0; i < TOOLS; i++) /* one as wide as the other */
        each = fmaxf(each, floorf(gw_text_w(t->f->f->small, text_get(text_lang_now, name[i]))) + 18.0f);
    each = fminf(each, floorf((map.w - 2.0f * GW_EDGE) / (float)TOOLS));
    all = each * (float)TOOLS;
    x = (brief.w > 0.0f ? brief.x : map.x + map.w) - GW_EDGE - all;
    if (which < 0)
        return nk_rect(x, map.y + GW_EDGE, all, TOOL_H);
    return nk_rect(x + each * (float)which, map.y + GW_EDGE, each, TOOL_H);
}

struct nk_rect ctl_layers_at(const ctl *t, struct nk_rect map) { return tool_at(t, map, TOOL_LAYERS); }

/* 1: it was pressed. on: what it opens is open, or it shows something. */
static int tool(ctl *t, struct nk_rect map, int which, const char *name, int on)
{
    struct nk_context *ctx = t->f->ctx;
    const struct nk_rect r = tool_at(t, map, which);
    const struct nk_user_font *f = t->f->f->small;
    struct nk_style_button b = ctx->style.button;
    int hit;
    b.normal = nk_style_item_color(on ? GW_HOVER : C_NONE);
    b.hover = b.active = nk_style_item_color(GW_HOVER);
    b.border = 0.0f;
    b.rounding = 5.0f;
    gw_at(ctx, nk_rect(r.x + 1.0f, r.y + 1.0f, r.w - 2.0f, r.h - 2.0f));
    hit = nk_button_label_styled(ctx, &b, "");
    ctl_text(t, r.x + (r.w - gw_text_w(f, name)) / 2.0f, r.y + (r.h - f->height) / 2.0f, r.w, name, f, GW_TEXT);
    return hit;
}

static void tools(ctl *t, struct nk_rect map)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const struct nk_rect all = tool_at(t, map, -1);
    int i;
    nk_fill_rect(cv, all, 6.0f, nk_rgba(20, 26, 35, 235));
    nk_stroke_rect(cv, all, 6.0f, 1.0f, GW_LINE);
    for (i = 1; i < TOOLS; i++) {
        const float x = tool_at(t, map, i).x;
        nk_stroke_line(cv, x, all.y + 6.0f, x, all.y + all.h - 6.0f, 1.0f, GW_LINE);
    }
    if (tool(t, map, TOOL_AIRPORT, T(gui_sweatbox_map_fit_airport), 0))
        sbc_fit_airport(t->c);
    if (tool(t, map, TOOL_ALL, T(gui_sweatbox_map_fit_all), 0))
        ctl_fit_all(t, 0);
    if (tool(t, map, TOOL_LAYERS, T(gui_sweatbox_navigation_layers), t->nav->layers_open || (t->nav->layers != 0 && t->nav->set != NULL)))
        t->nav->layers_open = !t->nav->layers_open;
}

/* + and - while nothing is written: no command begins with one. */
static void zoom_keys(ctl *t)
{
    struct nk_input *in = &t->f->ctx->input;
    const int field = sbw_focused(t->w);
    if (!t->f->live || t->line[0] != '\0' || (field != 0 && field != EDIT_CMD) || in->keyboard.text_len != 1)
        return;
    if (in->keyboard.text[0] == '+' || in->keyboard.text[0] == '=')
        sbc_step(t->c, 1);
    else if (in->keyboard.text[0] == '-')
        sbc_step(t->c, -1);
    else
        return;
    in->keyboard.text_len = 0;
}

int ctl_map_mode(const ctl *t)
{
    return ctl_taxiing(t) ? MAP_TAXI : ctl_pushing(t) ? MAP_PUSH : ctl_exiting(t) ? MAP_EXIT : ctl_crossing(t) ? MAP_CROSS
           : ctl_naming(t) ? MAP_OTHER : t->side == SIDE_ADD ? MAP_ADD : ctl_nav_mode(t) != NAV_MODE_NONE ? MAP_FIX : MAP_SELECTS;
}

/* What the banner says: what to click, the same in few words for a small map, and what has come of it so far. */
typedef struct {
    const char *what, *brief;
    char so_far[sizeof ((ctl *)0)->plan_err];
    int bad;                 /* why it cannot be done */
    int send;                /* there is something to send */
    int mode;                /* MAP_* */
    char wait[200];          /* what is on its way to the map: `what` is that, and there is nothing to click yet. "" nothing */
    int percent;             /* so much of it is here, < 0 not known */
} saying;

/* The names of the places where the way of the line holds short: "A, 28L". */
static void hold_names(const sbx_route *w, char *out, size_t cap)
{
    gm_str s;
    size_t i;
    gm_str_init(&s, out, cap);
    for (i = 0; i < w->nhold; i++) {
        gm_str_puts(&s, i == 0 ? "" : ", ");
        gm_str_puts(&s, w->hold[i].name);
    }
}

static void say_way(const ctl *t, int push, saying *o)
{
    char names[SBX_MAX_HOLDS * (SBX_NAME_MAX + 2u) + 1u];
    const int feet = (int)(t->plan.length_ft + 0.5);
    o->bad = t->planned < 0;
    o->send = t->planned > 0;
    if (t->planned < 0)
        gw_copy(o->so_far, sizeof o->so_far, t->plan_err);
    else if (t->planned == 0)
        gw_copy(o->so_far, sizeof o->so_far, push ? "" : T(gui_sweatbox_map_banner_point));
    else if (push || t->plan.note[0] != '\0')
        gw_copy(o->so_far, sizeof o->so_far, t->plan.note[0] != '\0' ? t->plan.note : t->plan.todo);
    else {
        hold_names(&t->plan, names, sizeof names);
        if (names[0] != '\0')
            (void)text_snprintf(o->so_far, sizeof o->so_far, T(gui_sweatbox_control_way_holds), feet, names);
        else
            (void)text_snprintf(o->so_far, sizeof o->so_far, T(gui_sweatbox_control_way), feet);
    }
}

/* The map has not got yet what it is to show, and a click there would do nothing. 1: that is what the banner says, 0 it is not so,
 * -1: it is too early to say so, or anything else. */
static int on_its_way(ctl *t, saying *o)
{
    double since;
    int is;
    if (o->mode != MAP_SELECTS && (o->mode != MAP_ADD || t->add_how == ADD_ROUTE))
        return 0;
    is = ctl_wait_map(t, o->wait, sizeof o->wait, &o->percent, &since);
    if (is != 2) {
        o->wait[0] = '\0';
        return -is;
    }
    o->what = o->brief = o->wait;
    o->send = 0;
    if (o->percent < 0)
        gw_copy(o->so_far, sizeof o->so_far, ctl_wait_long(t, since));
    return 1;
}

/* 1, or 0: a click only selects, and the map is there to be looked at. */
static int what_to_do(ctl *t, saying *o)
{
    const char *more = t->line + strcspn(t->line, " ");
    const int mode = ctl_map_mode(t);
    int early;
    memset(o, 0, sizeof *o);
    o->mode = mode;
    o->send = more[strspn(more, " ")] != '\0';
    early = on_its_way(t, o);
    if (early > 0)
        return 1;
    switch (mode) {
    case MAP_TAXI:
        say_way(t, 0, o);
        o->what = t->planned > 0 ? T(gui_sweatbox_map_banner_taxi_on) : T(gui_sweatbox_map_banner_taxi);
        o->brief = t->planned > 0 ? T(gui_sweatbox_map_banner_taxi_on_short) : T(gui_sweatbox_map_banner_taxi_short);
        break;
    case MAP_PUSH:
        say_way(t, 1, o);
        o->what = T(gui_sweatbox_map_banner_push);
        o->brief = T(gui_sweatbox_map_banner_push_short);
        break;
    case MAP_EXIT:
        o->what = T(gui_sweatbox_map_banner_exit);
        o->brief = T(gui_sweatbox_map_banner_exit_short);
        break;
    case MAP_CROSS:
        o->what = T(gui_sweatbox_map_banner_cross);
        o->brief = T(gui_sweatbox_map_banner_cross_short);
        break;
    case MAP_OTHER: {
        const int how = ctl_naming(t);
        o->what = how == SCT_GIVES_WAY ? T(gui_sweatbox_map_banner_gives_way) : how == SCT_FOLLOWS ? T(gui_sweatbox_map_banner_follows)
                  : T(gui_sweatbox_map_banner_behind);
        o->brief = T(gui_sweatbox_map_banner_other_short);
        o->send = t->other_ac != 0;
        break;
    }
    case MAP_ADD:
        if (t->add_how == ADD_ROUTE) {
            o->what = t->nav->along.shows ? T(gui_sweatbox_map_banner_route) : t->nav->set != NULL ? T(gui_sweatbox_map_banner_no_route)
                      : t->nav->coming[0] != '\0' ? t->nav->coming : T(gui_sweatbox_navigation_banner_none);
            o->brief = t->nav->along.shows ? T(gui_sweatbox_map_banner_route_short) : o->what;
            o->send = 0;
            break;
        }
        o->what = t->add_how == ADD_STAND ? T(gui_sweatbox_map_banner_stand) : t->add_how == ADD_FINAL ? T(gui_sweatbox_map_banner_final)
                  : T(gui_sweatbox_map_banner_in);
        o->brief = t->add_how == ADD_STAND ? T(gui_sweatbox_map_banner_stand_short) : t->add_how == ADD_FINAL ? T(gui_sweatbox_map_banner_final_short)
                   : T(gui_sweatbox_map_banner_in_short);
        o->send = 0;
        break;
    case MAP_FIX: {
        const char *why;
        o->what = ctl_nav_banner(t, &o->brief, &why);
        gw_copy(o->so_far, sizeof o->so_far, why);
        break;
    }
    default:
        if (early < 0 || sbc_airports(t->c) > 0)
            return 0;
        o->what = T(gui_sweatbox_map_banner_no_airport);
        o->brief = T(gui_sweatbox_map_banner_no_airport_short);
        o->send = 0;
    }
    o->send &= t->can;
    return 1;
}

/* Beside the buttons at the corner, or below them where that is too narrow. It is as wide whatever it says: its own buttons stay
 * where they are. */
#define BANNER_W 540.0f
#define BANNER_LEAST 400.0f
static float banner_buttons(const ctl *t) { return ctl_fit(t, T(gui_sweatbox_map_cancel), 0, 0.0f) + ctl_fit(t, T(gui_sweatbox_control_send), 0, 0.0f) + 6.0f; }

static float banner_lead(const saying *o) { return o->wait[0] != '\0' ? 24.0f : 0.0f; } /* what goes round is before the words */

static struct nk_rect banner_at(const ctl *t, struct nk_rect map, const saying *o)
{
    const struct nk_rect corner = tool_at(t, map, -1);
    float w = corner.x - GW_EDGE - map.x - GW_EDGE, h = 40.0f, y = corner.y;
    if (w < BANNER_LEAST) {
        w = map.w - 2.0f * GW_EDGE;
        y = corner.y + corner.h + CTL_GAP;
    }
    w = w > BANNER_W ? BANNER_W : w;
    if (o->so_far[0] != '\0')
        h = 27.0f + gw_lines(nk_window_get_canvas(t->f->ctx), t->f->f->small, o->so_far, 0, 0, w - banner_buttons(t) - 3.0f * GW_EDGE - banner_lead(o) - (o->bad ? 14.0f : 0.0f),
                             GW_DIM, 0);
    return nk_rect(map.x + GW_EDGE, y, w, h < 40.0f ? 40.0f : h);
}

/* Everything that was begun is taken back. */
static void leave_mode(ctl *t)
{
    if (ctl_map_mode(t) == MAP_ADD) {
        t->side = SIDE_AIRCRAFT;
        return;
    }
    if (t->toast_on)
        ctl_forgive(t, t->toast.ac);
    ctl_write(t, "");
}

static void banner(ctl *t, const saying *o)
{
    struct nk_command_buffer *cv = nk_window_get_canvas(t->f->ctx);
    const struct nk_rect r = t->banner;
    const float both = banner_buttons(t), stop = ctl_fit(t, T(gui_sweatbox_map_cancel), 0, 0.0f), lead = banner_lead(o),
                room = r.w - both - 3.0f * GW_EDGE - lead, x = r.x + GW_EDGE + lead, right = r.x + r.w - GW_EDGE,
                y = r.y + (r.h > 60.0f ? 8.0f : (r.h - 26.0f) / 2.0f);
    const struct nk_user_font *ui = t->f->f->ui;
    const float line = r.y + (o->so_far[0] != '\0' ? 5.0f : (r.h - ui->height) / 2.0f - (o->wait[0] != '\0' && o->percent >= 0 ? 3.0f : 0.0f));
    ctl_card(cv, r);
    if (o->mode != MAP_SELECTS)
        nk_stroke_rect(cv, r, 6.0f, 1.0f, GW_ACCENT);
    ctl_text(t, x, line, room, gw_text_w(ui, o->what) <= room ? o->what : o->brief, ui, GW_TEXT);
    if (o->wait[0] != '\0') {
        ctl_spinner(t, r.x + GW_EDGE + 7.0f, r.y + r.h / 2.0f, 6.5f, GW_ACCENT);
        if (o->percent >= 0)
            gw_part(cv, nk_rect(x, r.y + r.h - 9.0f, o->mode == MAP_SELECTS ? right - x : room, 3.0f), o->percent, GW_ACCENT);
    }
    if (o->so_far[0] != '\0') {
        if (o->bad)
            gw_dot(cv, x + 4.0f, r.y + 28.0f, 3.5f, GW_ERR);
        (void)gw_lines(cv, t->f->f->small, o->so_far, x + (o->bad ? 14.0f : 0.0f), r.y + 22.0f, room - (o->bad ? 14.0f : 0.0f), o->bad ? GW_TEXT : GW_DIM, 1);
    }
    if (o->mode == MAP_SELECTS)
        return;
    if (ctl_button(t, nk_rect(right - stop, y, stop, 26.0f), o->mode == MAP_ADD ? T(gui_sweatbox_map_close) : T(gui_sweatbox_map_cancel), "",
                   SCT_PLAIN | LOOK_STAYS))
        leave_mode(t);
    else if (o->send && ctl_button(t, nk_rect(right - both, y, both - stop - 6.0f, 26.0f), T(gui_sweatbox_control_send), "", SCT_FIRST | LOOK_STAYS))
        ctl_send_line(t);
}

/* An aircraft is not in view: which way it is, at the map's edge. */
static struct nk_rect away_at(const ctl *t, struct nk_rect r, uint64_t ac, const char *cs, char *z, size_t cap)
{
    const ctl_pose *p = ctl_pose_of(t, ac);
    const sbv_view *v = sbc_view(t->c);
    struct nk_rect b = {0, 0, 0, 0};
    double x, y, mx = (double)(r.x + r.w / 2.0f), my = (double)(r.y + r.h / 2.0f), dx, dy, k, hw, hh, kx, ky;
    char n[24];
    int i;
    gm_str s;
    if (p == NULL || v->ppf <= 0.0 || v->w <= 0.0f)
        return b;
    sbv_screen(v, sbc_xy(t->c, p->at), &x, &y);
    if (x >= (double)r.x && y >= (double)r.y && x <= (double)(r.x + r.w) && y <= (double)(r.y + r.h))
        return b;
    dx = x - mx;
    dy = y - my;
    gm_str_init(&s, n, sizeof n);
    gm_str_fixed(&s, hypot(dx, dy) / v->ppf / NM, 1);
    (void)text_snprintf(z, cap, T(gui_sweatbox_map_away), cs, n);
    b.w = gw_text_w(t->f->f->small, z) + 38.0f;
    b.h = 24.0f;
    hw = (double)(r.w - b.w) / 2.0 - (double)GW_EDGE;
    hh = (double)(r.h - b.h) / 2.0 - 44.0; /* clear of the buttons above and the scale below */
    kx = fabs(dx) > 1.0 ? hw / fabs(dx) : 1e9;
    ky = fabs(dy) > 1.0 ? hh / fabs(dy) : 1e9;
    k = kx < ky ? kx : ky;
    b.x = (float)(mx + dx * k) - b.w / 2.0f;
    b.y = (float)(my + dy * k) - b.h / 2.0f;
    for (i = 0; i < 40; i++) { /* clear of the buttons, and beside its line, not on it: that comes from the same side */
        struct nk_rect q = b;
        int step = i % 20;
        float by = (float)((step + 1) / 2) * (step & 1 ? -18.0f : 18.0f);
        q.x += kx < ky ? 0.0f : by;
        q.y += kx < ky ? by : 0.0f;
        if (q.x >= r.x + GW_EDGE - 0.5f && q.x + q.w <= r.x + r.w - GW_EDGE + 0.5f && q.y >= r.y + 44.0f && q.y + q.h <= r.y + r.h - 44.0f && !sbc_blocked(t->c, q) &&
            (i >= 20 || !sbc_line_in(t->c, q)))
            return q;
    }
    for (i = 1; i < 12; i++) { /* a small map: farther in */
        struct nk_rect q = b;
        q.y += (float)i * (b.y > (float)my ? -20.0f : 20.0f);
        if (!sbc_blocked(t->c, q))
            return q;
    }
    return b;
}

/* An aircraft in the middle of the map, as near as the map is, but the field about it. */
static void look_at(ctl *t, uint64_t ac)
{
    const ctl_pose *p = ctl_pose_of(t, ac);
    const sbv_view *v = sbc_view(t->c);
    double across = v->ppf > 0.0 ? (double)v->w / v->ppf / NM : 0.0;
    if (p != NULL)
        sbc_look(t->c, p->at, across > 0.0 && across < 1.0 ? 1.0 : 0.0);
}

void ctl_look(ctl *t) { look_at(t, t->sel); }

void ctl_middle(ctl *t)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    const ctl_pose *p = ctl_pose_of(t, t->sel);
    const sbv_view *v = sbc_view(t->c);
    if (a == NULL || p == NULL)
        return;
    if (!a->on_ground && v->ppf > 0.0 && (double)v->w / v->ppf < NM) /* in the air so close a map would show nothing about it */
        look_at(t, t->sel);
    else
        sbc_glide_mid(t->c, p->at);
}

/* A click there shows it. */
static void draw_away(ctl *t, struct nk_rect r, struct nk_rect b, const char *z, uint64_t ac)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_command_buffer *cv = nk_window_get_canvas(ctx);
    struct nk_style_button s = ctx->style.button;
    float ax = r.x + r.w / 2.0f, ay = r.y + r.h / 2.0f, dx = b.x + b.w / 2.0f - ax, dy = b.y + b.h / 2.0f - ay, n = hypotf(dx, dy),
          cx = b.x + 16.0f, cy = b.y + 12.0f;
    if (n < 1.0f)
        return;
    dx /= n;
    dy /= n;
    s.normal = nk_style_item_color(ac == t->sel ? GW_ACCENT_DIM : C_TAG);
    s.hover = s.active = nk_style_item_color(nk_rgb(40, 76, 126));
    s.border_color = ac == t->sel ? GW_ACCENT : NAV_LOOKED;
    s.border = 1.0f;
    s.rounding = 12.0f;
    gw_at(ctx, b);
    if (nk_button_label_styled(ctx, &s, ""))
        look_at(t, ac);
    nk_fill_triangle(cv, cx + 7.0f * dx, cy + 7.0f * dy, cx - 5.0f * dx - 5.0f * dy, cy - 5.0f * dy + 5.0f * dx,
                     cx - 5.0f * dx + 5.0f * dy, cy - 5.0f * dy - 5.0f * dx, GW_TEXT);
    gw_text(cv, b.x + 28.0f, b.y + 6.0f, z, t->f->f->small, GW_TEXT);
}

/* All aircraft in view, and the airports where somebody works; whole: every airport. */
void ctl_fit_all(ctl *t, int whole)
{
    static sbx_pt p[sizeof t->pose / sizeof t->pose[0] + SESSION_AIRPORTS + 1u];
    const sbx_apt *d = sbc_apt(t->c, "");
    size_t n = 0, k;
    int i;
    if (d != NULL && sbx_apt_centre(d, &p[0]) == 0)
        n = 1;
    for (k = 0; k < t->v->nairports && k < SESSION_AIRPORTS; k++) {
        const v2_sbx_airport *a = &t->v->airports[k].r;
        if ((n > 0 && k == 0) || (!whole && !a->worked && !a->primary) || (a->lat_e7 == 0 && a->lon_e7 == 0))
            continue;
        p[n].lat = a->lat_e7 * 1e-7;
        p[n++].lon = a->lon_e7 * 1e-7;
    }
    for (i = 0; i < t->npose; i++)
        p[n++] = t->pose[i].at;
    if (n > 1u)
        sbc_fit_points(t->c, p, n);
    else
        ctl_ground_fit(t);
}

/* The colour of the runway that the aircraft selected was told, or is being told now. */
static void light_runway(ctl *t)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    const sbx_apt *d = sel_apt(t);
    char to[24] = "";
    about(t, sel_home(t));
    if (ctl_taxiing(t))
        goes_to(ctl_way_line(t), to, sizeof to);
    gw_upper(to);
    if (to[0] != '\0' && d != NULL && sbx_apt_find(d, SBX_RUNWAY, to, NULL) >= 0)
        sbc_runway(t->c, to, NAV_LOOKED);
    else
        sbc_runway(t->c, a != NULL && a->runway[0] != '\0' ? a->runway : NULL, NAV_GIVEN);
    sbc_about(t->c, "");
}

/* An airport that is a ring, or its code, is under the mouse, and nothing else: a double click goes there. */
static void ring_mode(ctl *t, const sbc_mouse *m, const char *icao)
{
    char z[96];
    if (m->click && m->twice) {
        ctl_ground_go(t, icao);
        return;
    }
    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_ring_go), icao);
    ctl_beside(t, z, GW_TEXT);
}

/* The same for an airport of the world, which is a circle. */
static void dot_mode(ctl *t, const sbc_mouse *m, const sdt_dot *x)
{
    const int off = sbxc_airport_of(sbw_box(t->w), x->code) != NULL ? 0 : ctl_off(t);
    char z[160];
    ctl_ring(t, x->at, t->dots.r + 2.5f, GW_TEXT);
    if (m->click && m->twice && !off) {
        ctl_ground_to(t, x->code, x->at);
        return;
    }
    if (off) /* who only looks on */
        gw_copy(z, sizeof z, x->code);
    else
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_ring_go), x->code);
    ctl_beside(t, z, GW_TEXT);
}

/* Where an airport is on its way to the map something goes round. */
static void loads(ctl *t)
{
    sbx_pt at;
    double x, y;
    if (ctl_ground_loads(t, &at)[0] == '\0' || (at.lat == 0.0 && at.lon == 0.0) || !ctl_wait_shown(t, t->wait.at_since))
        return;
    sbv_screen(sbc_view(t->c), sbc_xy(t->c, at), &x, &y);
    if (gw_in_rect(nk_rect(sbc_view(t->c)->x + 12.0f, sbc_view(t->c)->y + 12.0f, sbc_view(t->c)->w - 24.0f, sbc_view(t->c)->h - 24.0f), (float)x, (float)y))
        ctl_spinner(t, (float)x, (float)y, 11.0f, GW_TEXT);
}

void ctl_map(ctl *t, struct nk_rect r)
{
    const int mode = ctl_map_mode(t), route = mode == MAP_TAXI || mode == MAP_PUSH;
    saying says;
    int talks, used, n = 0, i;
    uint64_t under[UNDER_MAX], hover = 0, off[2];
    struct nk_rect away[2] = {{0, 0, 0, 0}, {0, 0, 0, 0}}; /* the one selected, and the one that the line names */
    char away_z[2][96];
    const char *ring;
    const sdt_dot *dot;
    sbc_mouse m;
    look_at_other(t, mode);
    talks = what_to_do(t, &says);
    mark_stands(t);
    look_at_gone(t);
    light_runway(t);
    zoom_keys(t);
    sbc_block(t->c, tool_at(t, r, -1));
    t->banner = talks ? banner_at(t, r, &says) : nk_rect(0, 0, 0, 0);
    if (talks)
        sbc_block(t->c, t->banner);
    ctl_nav_block(t, r);
    off[0] = t->sel;
    off[1] = t->other_ac;
    for (i = 0; i < 2; i++) {
        const v2_sbx_aircraft *a = i == 1 && off[i] != 0 ? sbxc_aircraft(sbw_box(t->w), off[i]) : NULL;
        if (off[i] != 0)
            away[i] = away_at(t, r, off[i], a != NULL ? a->callsign : t->sel_cs, away_z[i], sizeof away_z[i]);
        if (away[i].w > 0.0f)
            sbc_block(t->c, away[i]);
    }
    sbc_show(t->c, SBC_SHOW_ALL | SBC_SHOW_QUIET | (mode != MAP_SELECTS && mode != MAP_FIX && mode != MAP_OTHER ? (unsigned)SBC_SHOW_DETAIL : 0u));
    if (route || mode == MAP_EXIT || mode == MAP_CROSS) /* its names are needed there */
        about(t, sel_home(t));
    sbc_begin(t->c, t->f->ctx, r, t->f->f, t->f->scale, t->f->now, t->f->live && t->split == 0);
    m = sbc_mouse_of(t->c);
    ctl_dots_draw(t);
    if (m.over)
        n = aircraft_at(t, m.x, m.y, under);
    hover = click_takes(t, t->sel, m.x, m.y, under, n);
    for (i = 0; i < n && under[i] != t->sel; i++) {}
    used = ctl_nav_map(t, r, mode == MAP_OTHER ? NAV_MAP_SHOWS : mode == MAP_SELECTS || mode == MAP_FIX ? NAV_MAP_TAKES : NAV_MAP_NOTHING, i < n ? t->sel : hover);
    if (used) {
    } else if (m.menu && n > 0 && under[0] != t->sel && mode != MAP_SELECTS && !m.shift) /* also while something is chosen: that is kept for its aircraft */
        menu_for(t, under[0], m.x, m.y);
    else if (route)
        taxi_mode(t);
    else if (mode == MAP_EXIT)
        exit_mode(t);
    else if (mode == MAP_CROSS)
        cross_mode(t);
    else if (mode == MAP_ADD)
        add_mode(t);
    else if (mode == MAP_OTHER)
        hover = other_mode(t, &m, under, n);
    else if (m.menu && n > 0)
        menu_for(t, under[0], m.x, m.y);
    else if (m.click && hover != 0) {
        ctl_select(t, hover, 1);
        t->click_ac = hover;
        t->click_x = m.x;
        t->click_y = m.y;
    } else if (mode == MAP_SELECTS && m.over && !m.menu && (ring = sbc_ring_at(t->c, m.x, m.y)) != NULL)
        ring_mode(t, &m, ring);
    else if (mode == MAP_SELECTS && m.over && !m.menu && (dot = ctl_dot_at(t, m.x, m.y)) != NULL)
        dot_mode(t, &m, dot);
    else if (m.menu && t->can && ctl_sel(t) != NULL && ctl_sel(t)->on_ground && sel_apt(t) != NULL) { /* go there */
        sbc_hit h;
        sbr_place p;
        if (sbc_pick_of(t->c, sel_home(t), m.x, m.y, 16.0, SBC_ON_ANY, &h)) {
            ctl_write(t, "taxi ");
            if (ready_route(t) == 0 && taxi_at(t, &m, 0, 0, &p))
                taxi_click(t, &p);
        }
    }
    if (!route && t->sel != 0)
        draw_told(t, 0);
    draw_other(t);
    draw_aircraft(t, mode == MAP_SELECTS || mode == MAP_OTHER ? hover : 0);
    if (t->s->paused) { /* the row above says it, in the same colour */
        struct nk_color c = GW_WARN;
        float k = 2.0f;
        sbc_fill(t->c, SBC_TOP, nk_rect(r.x, r.y, r.w, k), 0.0f, c);
        sbc_fill(t->c, SBC_TOP, nk_rect(r.x, r.y + r.h - k, r.w, k), 0.0f, c);
        sbc_fill(t->c, SBC_TOP, nk_rect(r.x, r.y, k, r.h), 0.0f, c);
        sbc_fill(t->c, SBC_TOP, nk_rect(r.x + r.w - k, r.y, k, r.h), 0.0f, c);
    }
    sbc_end(t->c);
    sbc_about(t->c, "");
    loads(t);
    for (i = 0; i < 2; i++)
        if (away[i].w > 0.0f)
            draw_away(t, r, away[i], away_z[i], off[i]);
    if (talks)
        banner(t, &says);
    tools(t, r);
    ctl_nav_over(t, r);
}
