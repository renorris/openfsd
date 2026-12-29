/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab's map: the aircraft, taxi routes and new aircraft by
 * clicking. See ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"
#include "gui/ui_sbxnav.h"

#include "sweatbox/types.h"

#include <math.h>
#include <string.h>

#define NM SBV_FT_PER_NM
#define RAD (3.14159265358979323846 / 180.0)
#define FINAL_NM 20.0     /* how far out a final is drawn */
#define REST_S 0.12       /* so long the mouse is still: then what a click adds is worked out exactly */
#define TIP_S 0.6         /* ... and then what can be done with a place that was clicked is said */

static const struct nk_color C_AC = {206, 215, 228, 255};
static const struct nk_color C_AC_GROUND = {150, 172, 200, 255};
static const struct nk_color C_EDGE = {8, 10, 14, 220};
static const struct nk_color C_TAG = {18, 23, 31, 215};
static const struct nk_color C_NEXT = {190, 218, 255, 255}; /* what a click would add to a way */
static const struct nk_color C_PAVED = {34, 39, 47, 255};   /* the middle of what is only outlined */
static const struct nk_color C_NONE = {0, 0, 0, 0};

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
    f.magvar = t->apt != NULL ? t->apt->magvar : 0.0;
    f.paused = t->s->paused;
    t->pose_at = t->f->now;
    for (i = 0; i < t->v->nac && n < (int)(sizeof next / sizeof next[0]); i++) {
        const v2_sbx_aircraft *a = &t->v->ac[i];
        const ctl_pose *was = (int)i < t->npose && t->pose[i].id == a->session ? &t->pose[i] : ctl_pose_of(t, a->session);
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

/* The second line of a tag: what one has to know of it now. */
static void tag_text(const ctl *t, const v2_sbx_aircraft *a, const ctl_pose *p, char *out, size_t cap)
{
    gm_str s;
    (void)t;
    gm_str_init(&s, out, cap);
    if (!a->on_ground) {
        gm_str_zpad(&s, (uint64_t)(p->alt_ft < 0.0 ? 0.0 : (p->alt_ft + 50.0) / 100.0), 3);
        gm_str_putc(&s, a->vs_fpm > 200 ? '+' : a->vs_fpm < -200 ? '-' : ' ');
        gm_str_zpad(&s, (uint64_t)(p->gs_kt + 0.5), 1);
        return;
    }
    if (sct_waits(a) == 2) {
        if (a->st == SBX_ST_HOLD_SHORT)
            gm_str_fmt(&s, T(gui_sweatbox_map_tag_short_of), a->hold_short);
        else
            gm_str_puts(&s, a->st == SBX_ST_POSITION ? T(gui_sweatbox_map_tag_lined_up) : a->st == SBX_ST_STOPPED ? T(gui_sweatbox_map_tag_go)
                            : T(gui_sweatbox_map_tag_clear));
        return;
    }
    gm_str_puts(&s, a->type);
    if (a->runway[0] != '\0' && a->st != SBX_ST_PARKED) {
        gm_str_puts(&s, " \xe2\x86\x92");
        gm_str_puts(&s, a->runway);
    }
}

static void draw_aircraft(ctl *t, uint64_t hover)
{
    double ppf = sbc_view(t->c)->ppf;
    int i, pass;
    for (pass = 0; pass < 2; pass++) /* the one selected above the others */
        for (i = 0; i < t->npose; i++) {
            const ctl_pose *p = &t->pose[i];
            const v2_sbx_aircraft *a = &t->v->ac[i];
            int sel = p->id == t->sel, waits = sct_waits(a) == 2, wrong = ctl_error_of(t, p->id) != NULL;
            sbv_xy at = sbc_xy(t->c, p->at);
            struct nk_color col = wrong ? GW_ERR : waits ? GW_WARN : a->on_ground ? C_AC_GROUND : C_AC;
            double dir = sbc_dir(t->c, p->at, p->dir), feet = length_ft(a);
            float half = (float)(feet * ppf / 2.0);
            char two[40];
            sbc_tag_def d;
            struct nk_rect box;
            double x, y;
            const sbv_view *v;
            if (sel != pass)
                continue;
            half = half < 8.0f ? 8.0f : half;
            sbc_aircraft(t->c, sel ? SBC_OVER : SBC_UNDER, at, dir, (char)(a->engine | 0x20), feet, 16.0f,
                         sel ? nk_rgb(255, 255, 255) : col, sel ? GW_ACCENT : C_EDGE);
            if (sel)
                sbc_symbol(t->c, SBC_UNDER, at, SBC_RING, half + 6.0f, 2.0f, GW_ACCENT);
            else if (p->id == hover)
                sbc_symbol(t->c, SBC_UNDER, at, SBC_RING, half + 6.0f, 1.0f, GW_DIM);
            if (!a->on_ground && ppf < 0.02) { /* where it will be in a minute */
                sbv_xy q[2];
                double trk = sbc_dir(t->c, p->at, p->track) * RAD, ft = p->gs_kt * NM / 60.0;
                q[0] = at;
                q[1].x = at.x + ft * sin(trk);
                q[1].y = at.y + ft * cos(trk);
                sbc_line(t->c, SBC_UNDER, q, 2, 1.0f, 0.0f, nk_rgba(col.r, col.g, col.b, 110));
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
            d.must = sel;
            /* who flies there matters more than the names of fixes, but for the next one of the aircraft selected */
            d.prio = p->id == hover ? 99 : !a->on_ground ? 97 : wrong || waits ? 80 : a->st == SBX_ST_PARKED ? 5 : 40;
            d.at = at;
            d.gap = half + 6.0f;
            d.leader = 1;
            d.far_out = a->on_ground ? 0.0f : 48.0f;
            d.back = sel ? nk_rgba(24, 52, 94, 240) : C_TAG;
            d.edge = sel ? GW_ACCENT : wrong ? GW_ERR : C_NONE;
            if (sel) { /* away from its line */
                d.to_x = -t->nav->lead_x;
                d.to_y = -t->nav->lead_y;
            }
            d.line[0] = a->callsign;
            d.col[0] = sel ? nk_rgb(255, 255, 255) : col;
            if (a->st != SBX_ST_PARKED || sel || p->id == hover || ppf > 0.12) {
                tag_text(t, a, p, two, sizeof two);
                d.line[1] = two;
                d.col[1] = waits ? GW_WARN : GW_DIM;
            }
            sbc_tag(t->c, &d);
        }
}

/* The aircraft under the mouse: its tag, or the nearest symbol. */
static uint64_t aircraft_at(const ctl *t, float mx, float my)
{
    uint64_t key = sbc_tag_at(t->c, mx, my), best = 0;
    double closest = 15.0, ppf = sbc_view(t->c)->ppf;
    int i;
    for (i = 0; i < t->npose; i++) {
        double x, y, d, half = length_ft(&t->v->ac[i]) * ppf / 2.0;
        if (key != 0 && ((t->pose[i].id & ((1ull << 47) - 1u)) == key || (t->pose[i].id & ((1ull << 47) - 1u)) == 0))
            return t->pose[i].id;
        sbv_screen(sbc_view(t->c), sbc_xy(t->c, t->pose[i].at), &x, &y);
        d = hypot(x - (double)mx, y - (double)my);
        if (d < closest || d < half) {
            closest = d < closest ? d : closest;
            best = t->pose[i].id;
        }
    }
    return best;
}

static void mark_stands(ctl *t)
{
    size_t i, k;
    if (t->apt == NULL || t->marks_gen == t->v->gen + 1u)
        return;
    t->marks_gen = t->v->gen + 1u;
    sbc_mark_none(t->c);
    for (i = 0; i < t->v->nac; i++)
        if (t->v->ac[i].on_ground && t->v->ac[i].on[0] != '\0' && t->v->ac[i].st == SBX_ST_PARKED)
            for (k = 0; k < t->apt->ns; k++)
                if (t->apt->s[k].kind == SBX_PARKING && strcmp(t->apt->s[k].name, t->v->ac[i].on) == 0)
                    sbc_mark(t->c, (int)k, SBC_MARK_TAKEN);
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
    sct_who_taxies(t->apt, a, sbxc_route(sbw_box(t->w), a->session), push, t->line, w);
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

static const sbr *ways_of(ctl *t)
{
    if (t->ways == NULL && t->apt != NULL)
        t->ways = sbr_new(t->apt);
    return t->ways;
}

void ctl_plan(ctl *t)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    const char *path = t->line + 4; /* "taxi", "push" */
    sbr_who who;
    sbx_pt from;
    char to[24];
    int moved, push = ctl_pushing(t);
    if ((!ctl_taxiing(t) && !push) || t->apt == NULL || (!push && path[strspn(path, " ")] == '\0') || ways_of(t) == NULL) {
        t->planned = 0;
        t->plan_line[0] = '\0';
        t->ncross = 0;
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
    t->ncross = 0;
    path += strspn(path, " ");
    who_taxies(t, a, push, &who);
    if (push)
        t->planned = sbx_route_plan(t->apt, who.ac.from, &who.ac, 1, path, &t->plan, text_lang_now, t->plan_err, sizeof t->plan_err) == 0;
    else
        t->planned = sbr_plan(t->ways, &who, path, &t->plan, t->plan_err, sizeof t->plan_err) == 0;
    t->planned = t->planned ? 1 : -1;
    if (t->planned == 1 && !push) {
        goes_to(t->line, to, sizeof to);
        t->ncross = sbr_crossings(t->apt, t->plan.pt, t->plan.npt, to, t->cross, sizeof t->cross / sizeof t->cross[0]);
    }
}

/* The route on the map belongs to the line: begun with it, and begun again when it was written by hand since. */
static int ready_route(ctl *t)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    sbr_who who;
    sbx_pt from;
    if (t->apt == NULL || a == NULL)
        return -1;
    if (ways_of(t) == NULL)
        return -1;
    from.lat = a->lat_e7 * 1e-7;
    from.lon = a->lon_e7 * 1e-7;
    if (strcmp(t->route.line, t->line) != 0 || t->route.line[0] == '\0' || t->way_ac != t->sel) {
        who_taxies(t, a, 0, &who);
        sbr_begin(&t->route, &who, t->line);
        t->held = t->pen = 0;
    } else if ((gm_dist_nm(from.lat, from.lon, t->way_from.lat, t->way_from.lon) * NM > 40.0 || t->way_told != told_way(t, a)) && !t->pen) {
        who_taxies(t, a, 0, &who);
        sbr_moved(t->ways, &t->route, &who);
        if (strcmp(t->route.line, t->line) != 0) /* it leaves the runway somewhere else than it seemed */
            ctl_write(t, t->route.line);
    } else
        return 0;
    t->way_ac = t->sel;
    t->way_from = from;
    t->way_told = told_way(t, a);
    t->seen_is = 0;
    return 0;
}

void ctl_way_free(ctl *t)
{
    sbr_end(&t->route);
    sbr_free(t->ways);
    t->ways = NULL;
    t->held = t->pen = t->seen_is = 0;
    sbx_route_free(&t->push_way);
    memset(&t->push_way, 0, sizeof t->push_way);
    t->push_line[0] = '\0';
    t->push_ok = 0;
}

/* Why a place cannot be put into the route: SBR_*. to: its name, NULL: it has none. */
static void why_not(int why, const char *to, char *z, size_t cap)
{
    if (why == SBR_NO_WAY && to != NULL)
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
        ctl_write(t, t->route.line);
        return;
    }
    why_not(why, to, z, sizeof z);
    sbw_say(t->w, SBW_WARN, why == SBR_LEFT_OUT ? T(gui_sweatbox_map_left_out_back) : z);
}

static sbr_place place_of(const ctl *t, const sbc_hit *h)
{
    sbr_place p;
    p.surface = h->surface;
    p.at = sbc_pt(t->c, h->at);
    return p;
}

/* The end of the runway that is nearer to that place. */
static const char *end_name(const ctl *t, const sbr_place *p)
{
    const sbx_surface *r = &t->apt->s[p->surface];
    return sbx_dist_ft(r->pt[0], p->at) <= sbx_dist_ft(r->pt[r->npt - 1u], p->at) ? r->name : r->name2;
}

static const char *name_of(const ctl *t, const sbr_place *p) { return p->surface == SBR_POINT ? NULL : t->apt->s[p->surface].name; }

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

/* Is the runway told to be held short of in the line? */
static int held_short(const ctl *t, const char *name)
{
    char other[SBX_NAME_MAX + 1] = "";
    const char *p = t->line;
    int in = 0, i = sbx_apt_find(t->apt, SBX_RUNWAY, name, NULL);
    if (i >= 0)
        gw_copy(other, sizeof other, strcmp(t->apt->s[i].name, name) == 0 ? t->apt->s[i].name2 : t->apt->s[i].name);
    for (;;) {
        size_t n;
        char z[24];
        p += strspn(p, " ");
        n = strcspn(p, " ");
        if (n == 0)
            return 0;
        if (n < sizeof z) {
            memcpy(z, p, n);
            z[n] = '\0';
            gw_upper(z);
            if (in && (strcmp(z, name) == 0 || (other[0] && strcmp(z, other) == 0)))
                return 1;
            in |= strcmp(z, "HS") == 0;
        }
        p += n;
    }
}

/* It holds short there: a square with a label. */
static void draw_hold(ctl *t, sbx_pt at, const char *name, uint64_t key)
{
    sbc_tag_def d;
    char z[96];
    memset(&d, 0, sizeof d);
    d.at = sbc_xy(t->c, at);
    sbc_symbol(t->c, SBC_OVER, d.at, SBC_SQUARE, 5.0f, 0.0f, GW_WARN);
    (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_hold_short), name);
    d.key = (1ull << 47) + key;
    d.must = 1; /* it is an instruction */
    d.gap = 11.0f;
    d.line[0] = z;
    d.col[0] = nk_rgb(30, 24, 8);
    d.back = GW_WARN;
    d.leader = 1;
    sbc_tag(t->c, &d);
}

/* Points of a way, dashed where it is pushed. */
static void draw_piece(ctl *t, const sbx_pt *pt, size_t n, float width, float dash, struct nk_color col)
{
    sbv_xy p[512];
    size_t i, k, m;
    for (i = 0; i + 1u < n; i += m - 1u) { /* in pieces that overlap by a point */
        m = n - i > 512u ? 512u : n - i;
        for (k = 0; k < m; k++)
            p[k] = sbc_xy(t->c, pt[i + k]);
        sbc_line(t->c, SBC_UNDER, p, m, width, dash, col);
    }
}

/* Where a way ends. */
static void way_end(ctl *t, sbx_pt at, struct nk_color col)
{
    struct nk_color edge = C_PAVED;
    edge.a = col.a;
    sbc_sign(t->c, SBC_OVER, sbc_xy(t->c, at), SBN_SIGN_END, 4.5f, 0.0, 1.0f, col, edge);
}

/* The way that the aircraft selected was told already, what is left of it. faint: another one is being put together. */
static void draw_told(ctl *t, int faint)
{
    const v2_sbx_route *r = sbxc_route(sbw_box(t->w), t->sel);
    const v2_sbx_aircraft *a = ctl_sel(t);
    const ctl_pose *pose = ctl_pose_of(t, t->sel);
    static sbx_pt p[V2_SBX_ROUTE_POINTS + 1u];
    struct nk_color col = NAV_GIVEN; /* the colours of a flight: ui_sbxnav.h */
    double at[V2_SBX_ROUTE_POINTS], all = 0.0, gone;
    size_t i, n = 0, back = 0;
    if (r == NULL || a == NULL || pose == NULL)
        return;
    col.a = faint ? 80 : col.a;
    for (i = 0; i < r->npoint; i++) {
        if (i > 0)
            all += gm_dist_nm(r->point[i - 1u].lat_e7 * 1e-7, r->point[i - 1u].lon_e7 * 1e-7, r->point[i].lat_e7 * 1e-7,
                              r->point[i].lon_e7 * 1e-7) * NM;
        at[i] = all;
    }
    gone = (double)a->way_ft + (t->s->paused ? 0.0 : pose->gs_kt * pose->age * NM / 3600.0);
    gone = r->length_ft > 0 ? gone * all / (double)r->length_ft : gone;
    p[n++] = pose->at;
    for (i = 0; i < r->npoint; i++) {
        if (at[i] <= gone + 5.0)
            continue;
        p[n].lat = r->point[i].lat_e7 * 1e-7;
        p[n].lon = r->point[i].lon_e7 * 1e-7;
        if (i <= r->back && r->back > 0)
            back = n;
        n++;
    }
    if (n < 2u)
        return; /* it is there */
    draw_piece(t, p, back + 1u, 3.0f, 6.0f, col);
    draw_piece(t, p + back, n - back, 3.0f, 0.0f, col);
    way_end(t, p[n - 1u], col);
    for (i = 0; i < r->nhold && !faint; i++)
        if ((a->way_held >> i & 1u) && r->hold[i].at < r->npoint && r->hold[i].name[0] != '\0') {
            sbx_pt h;
            h.lat = r->point[r->hold[i].at].lat_e7 * 1e-7;
            h.lon = r->point[r->hold[i].at].lon_e7 * 1e-7;
            draw_hold(t, h, r->hold[i].name, 32u + i);
        }
}

/* It holds short of a runway there by itself: nobody has to say so. */
static int held_anyway(const ctl *t, const char *name)
{
    size_t i;
    int rw = sbx_apt_find(t->apt, SBX_RUNWAY, name, NULL);
    for (i = 0; i < t->plan.nhold; i++)
        if (sbx_apt_find(t->apt, SBX_RUNWAY, t->plan.hold[i].name, NULL) == rw)
            return !held_short(t, name);
    return 0;
}

/* The points in the line, and the places that were clicked, which can be dragged. */
static void draw_points(ctl *t)
{
    const char *p = t->line + 4;
    int i, clicked = strcmp(t->route.line, t->line) == 0 && t->ways != NULL;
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
    struct nk_color way = NAV_LOOKED, faint = way;
    size_t i, cut = t->plan.npt;
    draw_points(t); /* where it holds short is over them */
    if (t->planned != 1 || t->plan.npt == 0)
        return;
    faint.a = 60;
    if (next != NULL && next->npt > 0) {
        double s = 0.0;
        for (i = 1; i <= next->from; i++)
            s += sbx_dist_ft(next->pt[i - 1u], next->pt[i]);
        cut = next->from == 0 ? 1u : near_on(t, &t->plan, next->pt[next->from], s) + 1u;
    }
    if (cut > t->plan.back) {
        draw_piece(t, t->plan.pt, t->plan.back + 1u, 4.0f, 7.0f, way);
        draw_piece(t, t->plan.pt + t->plan.back, cut - t->plan.back, 4.0f, 0.0f, way);
    }
    if (cut < t->plan.npt)
        draw_piece(t, t->plan.pt + cut - 1u, t->plan.npt - cut + 1u, 3.0f, 0.0f, faint);
    else
        way_end(t, t->plan.pt[t->plan.npt - 1u], way);
    for (i = 0; i < t->ncross; i++) { /* runways on the way: a click holds short of one */
        sbv_xy at = sbc_xy(t->c, t->cross[i].at);
        if (held_short(t, t->cross[i].name) || held_anyway(t, t->cross[i].name))
            continue;
        sbc_symbol(t->c, SBC_OVER, at, SBC_DOT, 6.0f, 0.0f, nk_rgb(30, 24, 10));
        sbc_symbol(t->c, SBC_OVER, at, SBC_RING, 6.0f, 2.0f, GW_WARN);
    }
    for (i = 0; i < t->plan.nhold; i++)
        if (t->plan.hold[i].at < t->plan.npt)
            draw_hold(t, t->plan.pt[t->plan.hold[i].at], t->plan.hold[i].name, i + 1u);
}

/* What is not in the line yet: from there to the mouse, and no farther. */
static void draw_next(ctl *t, const sbr_piece *w)
{
    size_t from = w->from;
    if (from < w->back) {
        draw_piece(t, w->pt + from, w->back - from + 1u, 3.0f, 7.0f, C_NEXT);
        from = w->back;
    }
    draw_piece(t, w->pt + from, w->npt - from, 3.0f, 0.0f, C_NEXT);
    sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, w->pt[w->npt - 1u]), SBC_RING, 4.5f, 2.0f, C_NEXT);
}

/* A ring about a stand, holding point or place that the mouse is on. */
void ctl_ring(ctl *t, sbx_pt at, float size, struct nk_color col)
{
    sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, at), SBC_RING, size, 2.5f, col);
}

/* A note beside the mouse: what a click does. */
void ctl_beside(ctl *t, const char *z, struct nk_color col)
{
    sbc_mouse m = sbc_mouse_of(t->c);
    const sbv_view *v = sbc_view(t->c);
    const struct nk_user_font *f = t->f->f->ui;
    float w = gw_text_w(f, z) + 16.0f, x = m.x + 16.0f, y = m.y + 18.0f;
    x = x + w > v->x + v->w ? m.x - w - 8.0f : x;
    y = y + 24.0f > v->y + v->h ? m.y - 32.0f : y;
    sbc_avoid(t->c, nk_rect(x, y, w, 23.0f));
    sbc_fill(t->c, SBC_TOP, nk_rect(x, y, w, 23.0f), 4.0f, nk_rgba(12, 16, 22, 235));
    sbc_text(t->c, SBC_TOP, x + 8.0f, y + 4.0f, z, f, col);
}

int ctl_way_back(ctl *t)
{
    if (strcmp(t->route.line, t->line) != 0 || t->ways == NULL || sbr_undo(t->ways, &t->route) != 0)
        return 0;
    put_route(t, 0, NULL);
    return 1;
}

/* The last place of the way was not meant. */
static void take_back(ctl *t)
{
    char line[sizeof t->line];
    size_t n;
    if (ctl_way_back(t))
        return;
    gw_copy(line, sizeof line, t->line);
    for (n = strlen(line); n > 5u && line[n - 1u] == ' '; n--) {}
    for (; n > 5u && line[n - 1u] != ' '; n--) {}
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

/* What the mouse is on, for a route: 1, or 0: nothing, or (point) exactly that point. */
static int taxi_at(ctl *t, const sbc_mouse *m, int point, sbr_place *p)
{
    sbc_hit h;
    p->surface = SBR_POINT;
    p->at = sbc_pt(t->c, m->at);
    if (point || !sbc_pick(t->c, m->x, m->y, reach_of(t), SBC_ON_ANY, &h))
        return 0;
    *p = place_of(t, &h);
    if (h.on == SBC_ON_RUNWAY && h.point < 0)
        p->at = sbc_pt(t->c, m->at);
    return 1;
}

/* Is the mouse on the symbol of the aircraft, and not on something else that is nearer to it? */
static int on_aircraft(ctl *t, const sbc_mouse *m)
{
    const ctl_pose *me = ctl_pose_of(t, t->sel);
    double off = me != NULL ? off_mouse(t, m, me->at) : 1e9;
    sbr_place p;
    return off < 5.0 || (off < 12.0 && mark_at(t, m) < 0 && (!taxi_at(t, m, 0, &p) || off_mouse(t, m, p.at) > off - 2.0));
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
        int last = i + 1 == t->route.n && taxi_at(t, m, 0, &p) && t->apt->s[p.surface].kind == SBX_TAXIWAY;
        t->held = last ? HELD_END : HELD_MARK + i;
    } else if (me != NULL && off_mouse(t, m, me->at) < 12.0)
        t->held = HELD_AIRCRAFT;
    else if (taxi_at(t, m, 0, &p) && t->apt->s[p.surface].kind == SBX_TAXIWAY)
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
    int on, kind, mark = t->held - HELD_MARK, bad;
    if (!(m->drag && m->moved) && !m->drop) {
        if (t->pen)
            sbr_pen_cancel(&t->route);
        t->pen = 0;
        return 0;
    }
    if (t->held == HELD_NOTHING)
        return 0;
    on = taxi_at(t, m, 0, &p);
    kind = on ? (int)t->apt->s[p.surface].kind : 0;
    if (mark >= 0) { /* a place goes somewhere else */
        bad = !on || sbr_move_try(t->ways, &t->route, mark, &p, &w) != 0;
        draw_way(t, bad ? NULL : &w);
        if (bad)
            ctl_beside(t, T(gui_sweatbox_map_drag_nowhere), GW_WARN);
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
    if (!t->pen) {
        sbc_hit h;
        from.surface = SBR_POINT;
        if (t->held == HELD_TAXIWAY && sbc_pick(t->c, m->from_x, m->from_y, reach_of(t), SBC_ON_TAXIWAY, &h))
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
            gw_copy(w.to, sizeof w.to, kind == SBX_RUNWAY ? end_name(t, &p) : t->apt->s[p.surface].name);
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
        t->seen = *p;
        t->seen_at = t->f->now;
        t->seen_is = sbr_try(t->ways, &t->route, p, &t->ahead) == 0 ? 1 : SBR_NO_WAY;
    }
    if (t->seen_is == 1 && t->f->now - t->seen_at > REST_S) {
        t->seen_is = sbr_settle(t->ways, &t->route, p, &t->ahead);
        t->seen_is = t->seen_is == 0 ? 2 : t->seen_is;
    }
    if (t->seen_is == 1)
        t->moving = 1;
}

static void taxi_mode(ctl *t, int choice)
{
    sbc_mouse m = sbc_mouse_of(t->c);
    sbr_place p;
    char z[200];
    size_t i;
    int point, on, kind, mark;
    draw_told(t, 1);
    if (t->apt == NULL || ready_route(t) != 0) {
        draw_way(t, NULL);
        return;
    }
    point = (t->points && choice) || m.shift;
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
    for (i = 0; i < t->ncross && !point; i++) {
        if (held_anyway(t, t->cross[i].name) || off_mouse(t, &m, t->cross[i].at) > 12.0)
            continue;
        draw_way(t, NULL);
        (void)text_snprintf(z, sizeof z, held_short(t, t->cross[i].name) ? T(gui_sweatbox_map_click_cross) : T(gui_sweatbox_map_click_hold),
                            t->cross[i].name);
        ctl_beside(t, z, GW_WARN);
        if (m.click)
            taxi_hold(t, t->cross[i].name);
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
            ctl_beside(t, mark + 1 == t->route.n ? T(gui_sweatbox_map_mark_last) : T(gui_sweatbox_map_mark), GW_TEXT);
        return;
    }
    t->on_mark = 0;
    on = taxi_at(t, &m, point, &p);
    kind = on ? (int)t->apt->s[p.surface].kind : 0;
    if (m.menu) { /* on a taxiway, runway or holding point: hold short of it; on anything else: that was not meant */
        draw_way(t, NULL);
        if (mark >= 0 || !on || kind == SBX_PARKING)
            take_back(t);
        else
            taxi_hold(t, t->apt->s[p.surface].name);
        return;
    }
    look_ahead(t, &p);
    draw_way(t, t->seen_is > 0 ? &t->ahead : NULL);
    if (t->seen_is > 0)
        draw_next(t, &t->ahead);
    if (kind == SBX_PARKING || kind == SBX_HOLD)
        ctl_ring(t, t->apt->s[p.surface].pt[0], 11.0f, GW_ACCENT);
    if (t->seen_is < 0)
        why_not(t->seen_is, on ? name_of(t, &p) : NULL, z, sizeof z);
    else if (!on)
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_click_point), (int)(t->ahead.ft + 0.5));
    else
        piece_text(&t->ahead, kind, z, sizeof z);
    ctl_beside(t, z, t->seen_is < 0 ? GW_WARN : GW_TEXT);
    if (m.click)
        taxi_click(t, &p);
}

/* A push back: a click on the taxiway says which, and on which side of the aircraft the nose will be. */
static void push_mode(ctl *t)
{
    const ctl_pose *p = ctl_pose_of(t, t->sel);
    sbc_mouse m = sbc_mouse_of(t->c);
    const sbx_surface *s;
    double best = 1e30, along;
    sbv_xy at, foot = {0, 0}, dir = {0, 0};
    char line[64], z[160], name[SBX_NAME_MAX + 1];
    gm_str o;
    sbc_hit h;
    size_t k;
    int hdg = 0;
    draw_told(t, 1);
    if (!m.over || t->apt == NULL || p == NULL || !sbc_pick(t->c, m.x, m.y, 24.0, SBC_ON_TAXIWAY, &h)) {
        draw_way(t, NULL);
        return;
    }
    s = &t->apt->s[h.surface];
    at = sbc_xy(t->c, p->at);
    for (k = 0; k + 1u < s->npt; k++) {
        sbv_xy a = sbc_xy(t->c, s->pt[k]), b = sbc_xy(t->c, s->pt[k + 1u]);
        double u, d = sbv_dist(at, a, b, &u);
        if (d < best) {
            best = d;
            foot.x = a.x + u * (b.x - a.x);
            foot.y = a.y + u * (b.y - a.y);
            dir.x = (b.x - a.x) / fmax(1.0, hypot(b.x - a.x, b.y - a.y));
            dir.y = (b.y - a.y) / fmax(1.0, hypot(b.x - a.x, b.y - a.y));
        }
    }
    along = (m.at.x - foot.x) * dir.x + (m.at.y - foot.y) * dir.y; /* along the taxiway, where it is pushed onto it */
    for (k = 0; k + 1u < sizeof name && s->name[k] != '\0'; k++)
        name[k] = (char)(s->name[k] >= 'A' && s->name[k] <= 'Z' ? s->name[k] - 'A' + 'a' : s->name[k]);
    name[k] = '\0';
    gm_str_init(&o, line, sizeof line);
    gm_str_puts(&o, "push ");
    gm_str_puts(&o, name);
    if (fabs(along) > 40.0) {
        sbv_xy to;
        sbx_pt f, q;
        to.x = foot.x + copysign(1000.0, along) * dir.x;
        to.y = foot.y + copysign(1000.0, along) * dir.y;
        f = sbc_pt(t->c, foot);
        q = sbc_pt(t->c, to);
        hdg = (int)(fmod(gm_bearing_deg(f.lat, f.lon, q.lat, q.lon) + t->apt->magvar + 720.0, 360.0) + 0.5);
        hdg = hdg <= 0 ? 360 : hdg;
        gm_str_putc(&o, ' ');
        gm_str_zpad(&o, (uint64_t)hdg, 3);
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_click_push_facing), s->name, hdg);
    } else
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_click_push), s->name);
    if (strcmp(line, t->push_line) != 0 || t->push_ac != t->sel) { /* exactly where it goes, and nothing else */
        sbr_who who;
        char err[200];
        gw_copy(t->push_line, sizeof t->push_line, line);
        t->push_ac = t->sel;
        sbx_route_free(&t->push_way);
        memset(&t->push_way, 0, sizeof t->push_way);
        who_taxies(t, ctl_sel(t), 1, &who);
        t->push_ok = sbx_route_plan(t->apt, who.ac.from, &who.ac, 1, line + 5, &t->push_way, text_lang_now, err, sizeof err) == 0;
    }
    if (strcmp(line, t->line) == 0 || !t->push_ok || t->push_way.npt == 0)
        draw_way(t, NULL);
    else {
        size_t back = t->push_way.back;
        draw_piece(t, t->push_way.pt, back + 1u, 3.0f, 7.0f, C_NEXT);
        draw_piece(t, t->push_way.pt + back, t->push_way.npt - back, 3.0f, 0.0f, C_NEXT);
        ctl_ring(t, t->push_way.pt[t->push_way.npt - 1u], 4.5f, C_NEXT);
    }
    ctl_beside(t, z, GW_TEXT);
    if (m.click)
        ctl_write(t, line);
}

/* Leaving the runway: a click on the taxiway says where. */
static void exit_mode(ctl *t)
{
    sbc_mouse m = sbc_mouse_of(t->c);
    char line[64];
    sbc_hit h;
    gm_str o;
    const char *p;
    if (!m.over || t->apt == NULL || !sbc_pick(t->c, m.x, m.y, 24.0, SBC_ON_TAXIWAY, &h) ||
        !sct_meets(t->apt, (size_t)h.surface, ctl_sel(t)->runway))
        return;
    sbc_symbol(t->c, SBC_OVER, h.at, SBC_RING, 9.0f, 2.5f, GW_ACCENT);
    ctl_beside(t, t->apt->s[h.surface].name, GW_TEXT);
    if (!m.click)
        return;
    gm_str_init(&o, line, sizeof line);
    gm_str_puts(&o, "exit ");
    for (p = t->apt->s[h.surface].name; *p != '\0'; p++)
        gm_str_putc(&o, (char)(*p >= 'A' && *p <= 'Z' ? *p - 'A' + 'a' : *p));
    ctl_write(t, line);
}

/* ---- new aircraft ------------------------------------------------------------------------------ */

static void add_at(ctl *t, const char *where, const char *label)
{
    char line[80];
    sbc_mouse m = sbc_mouse_of(t->c);
    ctl_beside(t, label, GW_TEXT);
    if (!m.click)
        return;
    ctl_add_line(t, where, line, sizeof line);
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
    sbx_pt mid;
    sbv_xy c;
    if (t->apt == NULL)
        return;
    gm_str_init(&s, where, sizeof where);
    gm_str_init(&q, miles, sizeof miles);
    if (t->add_how == ADD_STAND) {
        sbc_hit h;
        if (!m.over || !sbc_pick(t->c, m.x, m.y, 40.0, SBC_ON_STAND, &h))
            return;
        ctl_ring(t, t->apt->s[h.surface].pt[0], 11.0f, GW_ACCENT);
        gm_str_putc(&s, '@');
        gm_str_puts(&s, t->apt->s[h.surface].name);
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_add_stand), t->apt->s[h.surface].name);
        add_at(t, where, z);
        return;
    }
    if (t->add_how == ADD_FINAL) {
        double best = 70.0, nm = 0.0;
        char end[SBX_NAME_MAX + 1] = "";
        sbv_xy at = {0, 0};
        for (i = 0; i < t->apt->ns; i++) {
            const sbx_surface *r = &t->apt->s[i];
            int e;
            for (e = 0; r->kind == SBX_RUNWAY && r->npt > 1u && e < 2; e++) {
                sbv_xy a = sbc_xy(t->c, r->pt[e ? r->npt - 1u : 0]), b = sbc_xy(t->c, r->pt[e ? 0 : r->npt - 1u]), p[2], tick[2];
                double len = hypot(a.x - b.x, a.y - b.y), ux, uy, d, u;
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
                d = sbv_dist(m.at, p[0], p[1], &u) * sbc_view(t->c)->ppf;
                if (!m.over || d >= best || u <= 0.0)
                    continue;
                best = d;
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
        add_at(t, where, z);
        return;
    }
    if (sbx_apt_centre(t->apt, &mid) != 0)
        return;
    c = sbc_xy(t->c, mid);
    for (i = 1; i <= 6; i++)
        sbc_circle(t->c, SBC_LINES, c, 5.0 * (double)i * NM, 1.0f, 5.0f, nk_rgba(86, 166, 255, 90));
    if (m.over) {
        sbx_pt p = sbc_pt(t->c, m.at);
        double nm = gm_dist_nm(mid.lat, mid.lon, p.lat, p.lon), brg = gm_bearing_deg(mid.lat, mid.lon, p.lat, p.lon) + t->apt->magvar;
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
        add_at(t, where, z);
    }
}

/* ---- the map ------------------------------------------------------------------------------------ */

/* brief: the same in few words, for a small map. */
static void banner(ctl *t, struct nk_rect r, const char *z, const char *brief, struct nk_color back, struct nk_color text)
{
    const struct nk_user_font *f = t->f->f->small;
    float w = gw_text_w(f, z) + 24.0f;
    struct nk_rect b;
    char o[320];
    if (w > r.w - 186.0f) {
        z = brief;
        w = gw_text_w(f, z) + 24.0f;
    }
    w = w > r.w - 186.0f ? r.w - 186.0f : w;
    b = nk_rect(r.x + 10.0f, r.y + 10.0f, w, 24.0f);
    gw_fit(f, z, w - 20.0f, o, sizeof o);
    sbc_fill(t->c, SBC_TOP, b, 5.0f, back);
    sbc_text(t->c, SBC_TOP, b.x + 11.0f, b.y + 6.0f, o, f, text);
}

/* The selected aircraft is not in view: which way it is, at the map's edge. */
static struct nk_rect away_at(const ctl *t, struct nk_rect r, char *z, size_t cap)
{
    const ctl_pose *p = ctl_pose_of(t, t->sel);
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
    (void)text_snprintf(z, cap, T(gui_sweatbox_map_away), t->sel_cs, n);
    b.w = gw_text_w(t->f->f->small, z) + 38.0f;
    b.h = 24.0f;
    hw = (double)(r.w - b.w) / 2.0 - 10.0;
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
        if (q.x >= r.x + 10.0f && q.x + q.w <= r.x + r.w - 10.0f && q.y >= r.y + 44.0f && q.y + q.h <= r.y + r.h - 44.0f && !sbc_blocked(t->c, q) &&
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

static void draw_away(ctl *t, struct nk_rect r, struct nk_rect b, const char *z)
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
    s.normal = nk_style_item_color(GW_ACCENT_DIM);
    s.hover = s.active = nk_style_item_color(nk_rgb(40, 76, 126));
    s.border_color = GW_ACCENT;
    s.border = 1.0f;
    s.rounding = 12.0f;
    gw_at(ctx, b);
    if (nk_button_label_styled(ctx, &s, ""))
        ctl_look(t);
    nk_fill_triangle(cv, cx + 7.0f * dx, cy + 7.0f * dy, cx - 5.0f * dx - 5.0f * dy, cy - 5.0f * dy + 5.0f * dx,
                     cx - 5.0f * dx + 5.0f * dy, cy - 5.0f * dy - 5.0f * dx, GW_TEXT);
    gw_text(cv, b.x + 28.0f, b.y + 6.0f, z, t->f->f->small, GW_TEXT);
}

/* The selected aircraft in the middle of the map, as near as the map is, but the field about it. */
void ctl_look(ctl *t)
{
    const ctl_pose *p = ctl_pose_of(t, t->sel);
    const sbv_view *v = sbc_view(t->c);
    double across = v->ppf > 0.0 ? (double)v->w / v->ppf / NM : 0.0;
    if (p != NULL)
        sbc_look(t->c, p->at, across > 0.0 && across < 1.0 ? 1.0 : 0.0);
}

/* All aircraft and the airport in view. */
void ctl_fit_all(ctl *t)
{
    sbx_pt p[sizeof t->pose / sizeof t->pose[0] + 1u];
    size_t n = 0;
    int i;
    if (t->apt != NULL && sbx_apt_centre(t->apt, &p[0]) == 0)
        n = 1;
    for (i = 0; i < t->npose; i++)
        p[n++] = t->pose[i].at;
    if (n > 1u)
        sbc_fit_points(t->c, p, n);
    else
        sbc_fit_airport(t->c);
}

void ctl_map(ctl *t, struct nk_rect r)
{
    struct nk_context *ctx = t->f->ctx;
    struct nk_rect tools = nk_rect(r.x + r.w - 166.0f, r.y + 10.0f, 156.0f, 26.0f);
    sbc_mouse m;
    uint64_t hover = 0;
    int used, choice, taxi = ctl_taxiing(t), push = ctl_pushing(t), leave = ctl_exiting(t),
        add = t->side == SIDE_ADD && !taxi && !push && !leave, wants = ctl_nav_mode(t);
    struct nk_rect how = nk_rect(r.x + 10.0f, r.y + 40.0f, 190.0f, 26.0f), away = {0, 0, 0, 0};
    char away_z[96];
    mark_stands(t);
    sbc_block(t->c, tools);
    ctl_nav_block(t, r);
    if (t->sel != 0)
        away = away_at(t, r, away_z, sizeof away_z);
    if (away.w > 0.0f)
        sbc_block(t->c, away);
    choice = taxi && r.w >= 520.0f && r.h >= 300.0f; /* on a small map with Shift only */
    if (choice)
        sbc_block(t->c, how);
    sbc_begin(t->c, ctx, r, t->f->f, t->f->scale, t->f->now, t->f->live && t->split == 0);
    m = sbc_mouse_of(t->c);
    if (m.over)
        hover = aircraft_at(t, m.x, m.y);
    used = ctl_nav_map(t, r, !taxi && !push && !leave && !add, hover);
    if (used) {
    } else if (taxi)
        taxi_mode(t, choice);
    else if (push)
        push_mode(t);
    else if (leave)
        exit_mode(t);
    else if (add)
        add_mode(t);
    else if (m.click && hover != 0)
        ctl_select(t, hover, 1);
    else if (m.menu && hover != 0)
        ctl_select(t, hover, 1);
    else if (m.menu && t->can && ctl_sel(t) != NULL && ctl_sel(t)->on_ground && t->apt != NULL) { /* go there */
        sbc_hit h;
        if (sbc_pick(t->c, m.x, m.y, 16.0, SBC_ON_ANY, &h)) {
            sbr_place p = place_of(t, &h);
            ctl_write(t, "taxi ");
            taxi_click(t, &p);
        }
    }
    if (!taxi && !push && t->sel != 0)
        draw_told(t, 0);
    draw_aircraft(t, taxi || push || leave || add || wants != NAV_MODE_NONE ? 0 : hover);
    if (t->s->paused) {
        struct nk_color c = GW_WARN;
        float k = 2.0f;
        sbc_fill(t->c, SBC_TOP, nk_rect(r.x, r.y, r.w, k), 0.0f, c);
        sbc_fill(t->c, SBC_TOP, nk_rect(r.x, r.y + r.h - k, r.w, k), 0.0f, c);
        sbc_fill(t->c, SBC_TOP, nk_rect(r.x, r.y, k, r.h), 0.0f, c);
        sbc_fill(t->c, SBC_TOP, nk_rect(r.x + r.w - k, r.y, k, r.h), 0.0f, c);
    }
    if (taxi)
        banner(t, r, t->points && choice ? T(gui_sweatbox_map_banner_points) : T(gui_sweatbox_map_banner_taxi),
               t->points && choice ? T(gui_sweatbox_map_banner_points_short) : T(gui_sweatbox_map_banner_taxi_short), nk_rgb(26, 54, 96), GW_TEXT);
    else if (push)
        banner(t, r, T(gui_sweatbox_map_banner_push), T(gui_sweatbox_map_banner_push_short), nk_rgb(26, 54, 96), GW_TEXT);
    else if (leave)
        banner(t, r, T(gui_sweatbox_map_banner_exit), T(gui_sweatbox_map_banner_exit_short), nk_rgb(26, 54, 96), GW_TEXT);
    else if (add)
        banner(t, r, t->add_how == ADD_STAND ? T(gui_sweatbox_map_banner_stand) : t->add_how == ADD_FINAL ? T(gui_sweatbox_map_banner_final)
               : T(gui_sweatbox_map_banner_in),
               t->add_how == ADD_STAND ? T(gui_sweatbox_map_banner_stand_short) : t->add_how == ADD_FINAL ? T(gui_sweatbox_map_banner_final_short)
               : T(gui_sweatbox_map_banner_in_short), nk_rgb(26, 54, 96), GW_TEXT);
    else if (wants != NAV_MODE_NONE) {
        const char *brief, *z = ctl_nav_banner(t, &brief);
        banner(t, r, z, brief, nk_rgb(26, 54, 96), GW_TEXT);
    }
    else if (t->apt == NULL)
        banner(t, r, T(gui_sweatbox_map_banner_no_airport), T(gui_sweatbox_map_banner_no_airport_short), nk_rgb(60, 48, 20), GW_TEXT);
    else if (t->s->paused)
        banner(t, r, T(gui_sweatbox_map_banner_paused), T(gui_sweatbox_map_banner_paused_short), nk_rgb(70, 54, 18), GW_TEXT);
    sbc_end(t->c);
    if (away.w > 0.0f)
        draw_away(t, r, away, away_z);
    if (choice) { /* what a click is */
        nk_fill_rect(nk_window_get_canvas(ctx), nk_rect(how.x - 4.0f, how.y - 4.0f, how.w + 8.0f, how.h + 8.0f), 6.0f,
                     nk_rgba(12, 16, 22, 215));
        if (ctl_button(t, nk_rect(how.x, how.y, 93.0f, 26.0f), T(gui_sweatbox_map_click_names), "", t->points ? SCT_PLAIN : SCT_ON))
            t->points = 0;
        if (ctl_button(t, nk_rect(how.x + 97.0f, how.y, 93.0f, 26.0f), T(gui_sweatbox_map_click_points), "", t->points ? SCT_ON : SCT_PLAIN))
            t->points = 1;
    }
    nk_fill_rect(nk_window_get_canvas(ctx), nk_rect(tools.x - 4.0f, tools.y - 4.0f, tools.w + 8.0f, tools.h + 8.0f), 6.0f,
                 nk_rgba(12, 16, 22, 215));
    if (ctl_button(t, nk_rect(tools.x, tools.y, 58.0f, 26.0f), T(gui_sweatbox_map_fit_airport), "", SCT_PLAIN))
        sbc_fit_airport(t->c);
    if (ctl_button(t, nk_rect(tools.x + 62.0f, tools.y, 34.0f, 26.0f), T(gui_sweatbox_map_fit_all), "", SCT_PLAIN))
        ctl_fit_all(t);
    if (ctl_button(t, nk_rect(tools.x + 100.0f, tools.y, 26.0f, 26.0f), "+", "", SCT_PLAIN))
        sbc_step(t->c, 1);
    if (ctl_button(t, nk_rect(tools.x + 130.0f, tools.y, 26.0f, 26.0f), "\xe2\x88\x92", "", SCT_PLAIN))
        sbc_step(t->c, -1);
    ctl_nav_over(t, r);
}
