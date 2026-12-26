/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab's map: the aircraft, taxi routes and new aircraft by
 * clicking. See ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"

#include <math.h>
#include <string.h>

#define NM SBV_FT_PER_NM
#define RAD (3.14159265358979323846 / 180.0)
#define FINAL_NM 20.0     /* how far out a final is drawn */
#define POSE_SETTLE_S 0.5 /* a correction is made good in about three times this; a word that came later
                           * than this would draw an aircraft backwards */
#define POSE_ALONE_S 2.0  /* so long an aircraft goes on without a word from the server */
#define POSE_JUMP_NM 0.2  /* moved farther than that: it was put there */

static const struct nk_color C_AC = {206, 215, 228, 255};
static const struct nk_color C_AC_GROUND = {150, 172, 200, 255};
static const struct nk_color C_EDGE = {8, 10, 14, 220};
static const struct nk_color C_TAG = {18, 23, 31, 215};
static const struct nk_color C_WAY = {86, 166, 255, 200};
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

/* The shortest way from b to a, -180 to 180. */
static double turn(double a, double b)
{
    double d = fmod(a - b, 360.0);
    return d > 180.0 ? d - 360.0 : d < -180.0 ? d + 360.0 : d;
}

void ctl_poses(ctl *t)
{
    static ctl_pose next[sizeof t->pose / sizeof t->pose[0]];
    size_t i;
    int n = 0;
    double now = t->f->now, dt = now - t->pose_at, var = t->apt != NULL ? t->apt->magvar : 0.0, keep;
    dt = dt < 0.0 ? 0.0 : dt;
    keep = exp(-dt / POSE_SETTLE_S);
    t->pose_at = now;
    for (i = 0; i < t->v->nac && n < (int)(sizeof next / sizeof next[0]); i++) {
        const v2_sbx_aircraft *a = &t->v->ac[i];
        const ctl_pose *was = (int)i < t->npose && t->pose[i].id == a->session ? &t->pose[i] : ctl_pose_of(t, a->session);
        ctl_pose *p = &next[n++];
        int word = was == NULL || was->lat_e7 != a->lat_e7 || was->lon_e7 != a->lon_e7 || was->rec_alt != a->alt_ft ||
                   was->rec_hdg != a->hdg;
        double dir = a->hdg - var, alt; /* west variation is positive */
        sbx_pt at;
        memset(p, 0, sizeof *p);
        p->id = a->session;
        p->lat_e7 = a->lat_e7;
        p->lon_e7 = a->lon_e7;
        p->rec_alt = a->alt_ft;
        p->rec_hdg = a->hdg;
        p->gs_kt = a->gs_kt;
        p->age = word ? 0.0 : t->s->paused ? was->age : was->age + dt;
        p->age = p->age > POSE_ALONE_S ? POSE_ALONE_S : p->age;
        at.lat = a->lat_e7 * 1e-7;
        at.lon = a->lon_e7 * 1e-7;
        gm_destination(at.lat, at.lon, a->track, a->gs_kt * p->age / 3600.0, &at.lat, &at.lon);
        alt = a->alt_ft + a->vs_fpm * p->age / 60.0;
        if (word && was != NULL) {
            sbx_pt had = was->at; /* and it would be here now */
            if (!t->s->paused)
                gm_destination(had.lat, had.lon, a->track, a->gs_kt * dt / 3600.0, &had.lat, &had.lon);
            if (sbx_dist_nm(had, at) < POSE_JUMP_NM) {
                p->off_lat = had.lat - at.lat;
                p->off_lon = had.lon - at.lon;
                p->off_dir = turn(was->dir, dir);
                p->off_alt = was->alt_ft - alt;
            }
        } else if (was != NULL) {
            p->off_lat = was->off_lat;
            p->off_lon = was->off_lon;
            p->off_dir = was->off_dir;
            p->off_alt = was->off_alt;
        }
        p->off_lat *= keep;
        p->off_lon *= keep;
        p->off_dir *= keep;
        p->off_alt *= keep;
        p->at.lat = at.lat + p->off_lat;
        p->at.lon = at.lon + p->off_lon;
        p->dir = dir + p->off_dir;
        p->alt_ft = alt + p->off_alt;
        if ((a->gs_kt > 0 && !t->s->paused) || fabs(p->off_dir) > 0.5 || fabs(p->off_lat) + fabs(p->off_lon) > 1e-6)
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
                double trk = sbc_dir(t->c, p->at, a->track) * RAD, ft = p->gs_kt * NM / 60.0;
                q[0] = at;
                q[1].x = at.x + ft * sin(trk);
                q[1].y = at.y + ft * cos(trk);
                sbc_line(t->c, SBC_UNDER, q, 2, 1.0f, 0.0f, nk_rgba(col.r, col.g, col.b, 110));
            }
            sbv_screen(sbc_view(t->c), at, &x, &y);
            box = nk_rect((float)x - half * 0.8f, (float)y - half * 0.8f, half * 1.6f, half * 1.6f);
            sbc_avoid(t->c, box);
            memset(&d, 0, sizeof d);
            d.key = p->id & ((1ull << 47) - 1u);
            d.key = d.key ? d.key : 1u;
            d.must = sel;
            d.prio = p->id == hover ? 90 : wrong || waits ? 80 : a->st == SBX_ST_PARKED ? 5 : a->on_ground ? 40 : 60;
            d.at = at;
            d.gap = half + 6.0f;
            d.leader = 1;
            d.back = sel ? nk_rgba(24, 52, 94, 240) : C_TAG;
            d.edge = sel ? GW_ACCENT : wrong ? GW_ERR : C_NONE;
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

void ctl_plan(ctl *t)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    const char *path = t->line + 4;
    sbx_pt from;
    char to[24];
    int moved;
    if (!ctl_taxiing(t) || t->apt == NULL || path[strspn(path, " ")] == '\0') {
        t->planned = 0;
        t->plan_line[0] = '\0';
        t->ncross = 0;
        return;
    }
    from.lat = a->lat_e7 * 1e-7;
    from.lon = a->lon_e7 * 1e-7;
    moved = gm_dist_nm(from.lat, from.lon, t->plan_from.lat, t->plan_from.lon) * NM > 40.0 && t->f->now - t->plan_at > 0.7;
    if (strcmp(t->plan_line, t->line) == 0 && t->route_ac == t->sel && !moved)
        return;
    gw_copy(t->plan_line, sizeof t->plan_line, t->line);
    t->route_ac = t->sel;
    t->plan_at = t->f->now;
    t->plan_from = from;
    sbx_route_free(&t->plan);
    memset(&t->plan, 0, sizeof t->plan);
    t->plan_err[0] = '\0';
    t->ncross = 0;
    path += strspn(path, " ");
    t->planned = sbx_route_plan(t->apt, from, path, &t->plan, text_lang_now, t->plan_err, sizeof t->plan_err) == 0 ? 1 : -1;
    if (t->planned == 1) {
        goes_to(t->line, to, sizeof to);
        t->ncross = sbr_crossings(t->apt, t->plan.pt, t->plan.npt, to, t->cross, sizeof t->cross / sizeof t->cross[0]);
    }
}

static int ready_route(ctl *t)
{
    const v2_sbx_aircraft *a = ctl_sel(t);
    sbx_pt from;
    if (t->apt == NULL || a == NULL)
        return -1;
    if (t->ways == NULL && (t->ways = sbr_new(t->apt)) == NULL)
        return -1;
    from.lat = a->lat_e7 * 1e-7;
    from.lon = a->lon_e7 * 1e-7;
    if (strcmp(t->route.line, t->line) != 0 || t->route.line[0] == '\0') /* begun, or written by hand since */
        sbr_begin(&t->route, from, a->on, t->line);
    return 0;
}

static void taxi_click(ctl *t, const sbc_hit *h)
{
    if (ready_route(t) != 0)
        return;
    if (sbr_click(t->ways, &t->route, h->surface, sbc_pt(t->c, h->at)) != 0) {
        char z[240];
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_no_way), t->apt->s[h->surface].name);
        sbw_say(t->w, SBW_WARN, z);
        return;
    }
    ctl_write(t, t->route.line);
}

static void taxi_hold(ctl *t, const char *name)
{
    if (ready_route(t) != 0)
        return;
    if (sbr_hold(t->ways, &t->route, name) != 0) {
        sbw_say(t->w, SBW_WARN, T(gui_sweatbox_map_holds_full));
        return;
    }
    ctl_write(t, t->route.line);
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

static void draw_way(ctl *t)
{
    sbv_xy p[512];
    size_t i, k, n;
    if (t->planned != 1)
        return;
    for (i = 0; i + 1u < t->plan.npt; i += n - 1u) { /* in pieces that overlap by a point */
        n = t->plan.npt - i > 512u ? 512u : t->plan.npt - i;
        for (k = 0; k < n; k++)
            p[k] = sbc_xy(t->c, t->plan.pt[i + k]);
        sbc_line(t->c, SBC_UNDER, p, n, 4.0f, 0.0f, C_WAY);
    }
    if (t->plan.npt > 0)
        sbc_symbol(t->c, SBC_UNDER, sbc_xy(t->c, t->plan.pt[t->plan.npt - 1u]), SBC_DOT, 5.0f, 0.0f, C_WAY);
    for (i = 0; i < t->ncross; i++) { /* runways on the way: a click holds short of one */
        sbv_xy at = sbc_xy(t->c, t->cross[i].at);
        if (held_short(t, t->cross[i].name))
            continue;
        sbc_symbol(t->c, SBC_OVER, at, SBC_DOT, 6.0f, 0.0f, nk_rgb(30, 24, 10));
        sbc_symbol(t->c, SBC_OVER, at, SBC_RING, 6.0f, 2.0f, GW_WARN);
    }
    for (i = 0; i < t->plan.nhold; i++) {
        sbc_tag_def d;
        char z[96];
        if (t->plan.hold[i].at >= t->plan.npt)
            continue;
        memset(&d, 0, sizeof d);
        d.at = sbc_xy(t->c, t->plan.pt[t->plan.hold[i].at]);
        sbc_symbol(t->c, SBC_OVER, d.at, SBC_SQUARE, 5.0f, 0.0f, GW_WARN);
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_hold_short), t->plan.hold[i].name);
        d.key = (1ull << 47) + i + 1u;
        d.prio = 99;
        d.gap = 11.0f;
        d.line[0] = z;
        d.col[0] = nk_rgb(30, 24, 8);
        d.back = GW_WARN;
        d.leader = 1;
        sbc_tag(t->c, &d);
    }
}

/* The surface the mouse is on, seen before it is clicked. */
static void glow(ctl *t, const sbc_hit *h, struct nk_color col)
{
    const sbx_surface *s = &t->apt->s[h->surface];
    sbv_xy p[64];
    size_t i;
    if (s->kind == SBX_PARKING || s->kind == SBX_HOLD) {
        sbc_symbol(t->c, SBC_OVER, sbc_xy(t->c, s->pt[0]), SBC_RING, 11.0f, 2.5f, col);
        return;
    }
    for (i = 0; i < s->npt && i < 64u; i++)
        p[i] = sbc_xy(t->c, s->pt[i]);
    col.a = 90;
    sbc_band(t->c, SBC_UNDER, p, i, s->width_ft > 0.0 ? s->width_ft : s->kind == SBX_RUNWAY ? 150.0 : 75.0, 5.0f, col);
}

/* A note beside the mouse: what a click does. */
static void beside(ctl *t, const char *z, struct nk_color col)
{
    sbc_mouse m = sbc_mouse_of(t->c);
    const sbv_view *v = sbc_view(t->c);
    const struct nk_user_font *f = t->f->f->ui;
    float w = gw_text_w(f, z) + 16.0f, x = m.x + 16.0f, y = m.y + 18.0f;
    x = x + w > v->x + v->w ? m.x - w - 8.0f : x;
    y = y + 24.0f > v->y + v->h ? m.y - 32.0f : y;
    sbc_fill(t->c, SBC_TOP, nk_rect(x, y, w, 23.0f), 4.0f, nk_rgba(12, 16, 22, 235));
    sbc_text(t->c, SBC_TOP, x + 8.0f, y + 4.0f, z, f, col);
}

static void taxi_mode(ctl *t)
{
    sbc_mouse m = sbc_mouse_of(t->c);
    sbc_hit h;
    char z[160];
    size_t i;
    draw_way(t);
    if (!m.over || t->apt == NULL)
        return;
    for (i = 0; i < t->ncross; i++) {
        double x, y;
        sbv_screen(sbc_view(t->c), sbc_xy(t->c, t->cross[i].at), &x, &y);
        if (hypot(x - (double)m.x, y - (double)m.y) > 12.0)
            continue;
        (void)text_snprintf(z, sizeof z, held_short(t, t->cross[i].name) ? T(gui_sweatbox_map_click_cross) : T(gui_sweatbox_map_click_hold),
                            t->cross[i].name);
        beside(t, z, GW_WARN);
        if (m.click)
            taxi_hold(t, t->cross[i].name);
        return;
    }
    if (!sbc_pick(t->c, m.x, m.y, 16.0, SBC_ON_ANY, &h))
        return;
    glow(t, &h, m.menu ? GW_WARN : GW_ACCENT);
    if (h.on == SBC_ON_STAND)
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_click_stand), t->apt->s[h.surface].name);
    else if (h.on == SBC_ON_RUNWAY) {
        const sbx_surface *r = &t->apt->s[h.surface];
        sbv_xy a = sbc_xy(t->c, r->pt[0]), b = sbc_xy(t->c, r->pt[r->npt - 1u]);
        (void)text_snprintf(z, sizeof z, T(gui_sweatbox_map_click_runway),
                            hypot(a.x - m.at.x, a.y - m.at.y) <= hypot(b.x - m.at.x, b.y - m.at.y) ? r->name : r->name2);
    } else
        gw_copy(z, sizeof z, t->apt->s[h.surface].name);
    beside(t, z, GW_TEXT);
    if (m.click)
        taxi_click(t, &h);
    else if (m.menu)
        taxi_hold(t, t->apt->s[h.surface].name);
}

/* ---- new aircraft ------------------------------------------------------------------------------ */

static void add_at(ctl *t, const char *where, const char *label)
{
    char line[80];
    sbc_mouse m = sbc_mouse_of(t->c);
    beside(t, label, GW_TEXT);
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
        glow(t, &h, GW_ACCENT);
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
            beside(t, T(gui_sweatbox_map_add_no_altitude), GW_WARN);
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
    int taxi = ctl_taxiing(t), add = t->side == SIDE_ADD && !taxi;
    struct nk_rect away = {0, 0, 0, 0};
    char away_z[96];
    mark_stands(t);
    sbc_block(t->c, tools);
    if (t->sel != 0)
        away = away_at(t, r, away_z, sizeof away_z);
    if (away.w > 0.0f)
        sbc_block(t->c, away);
    sbc_begin(t->c, ctx, r, t->f->f, t->f->scale, t->f->now, t->f->live && t->split == 0);
    m = sbc_mouse_of(t->c);
    if (m.over)
        hover = aircraft_at(t, m.x, m.y);
    if (taxi)
        taxi_mode(t);
    else if (add)
        add_mode(t);
    else if (m.click && hover != 0)
        ctl_select(t, hover, 1);
    else if (m.menu && hover != 0)
        ctl_select(t, hover, 1);
    else if (m.menu && t->can && ctl_sel(t) != NULL && ctl_sel(t)->on_ground && t->apt != NULL) { /* go there */
        sbc_hit h;
        if (sbc_pick(t->c, m.x, m.y, 16.0, SBC_ON_ANY, &h)) {
            ctl_write(t, "taxi ");
            taxi_click(t, &h);
        }
    }
    draw_aircraft(t, taxi || add ? 0 : hover);
    if (t->s->paused) {
        struct nk_color c = GW_WARN;
        float k = 2.0f;
        sbc_fill(t->c, SBC_TOP, nk_rect(r.x, r.y, r.w, k), 0.0f, c);
        sbc_fill(t->c, SBC_TOP, nk_rect(r.x, r.y + r.h - k, r.w, k), 0.0f, c);
        sbc_fill(t->c, SBC_TOP, nk_rect(r.x, r.y, k, r.h), 0.0f, c);
        sbc_fill(t->c, SBC_TOP, nk_rect(r.x + r.w - k, r.y, k, r.h), 0.0f, c);
    }
    if (taxi)
        banner(t, r, T(gui_sweatbox_map_banner_taxi), T(gui_sweatbox_map_banner_taxi_short), nk_rgb(26, 54, 96), GW_TEXT);
    else if (add)
        banner(t, r, t->add_how == ADD_STAND ? T(gui_sweatbox_map_banner_stand) : t->add_how == ADD_FINAL ? T(gui_sweatbox_map_banner_final)
               : T(gui_sweatbox_map_banner_in),
               t->add_how == ADD_STAND ? T(gui_sweatbox_map_banner_stand_short) : t->add_how == ADD_FINAL ? T(gui_sweatbox_map_banner_final_short)
               : T(gui_sweatbox_map_banner_in_short), nk_rgb(26, 54, 96), GW_TEXT);
    else if (t->apt == NULL)
        banner(t, r, T(gui_sweatbox_map_banner_no_airport), T(gui_sweatbox_map_banner_no_airport_short), nk_rgb(60, 48, 20), GW_TEXT);
    else if (t->s->paused)
        banner(t, r, T(gui_sweatbox_map_banner_paused), T(gui_sweatbox_map_banner_paused_short), nk_rgb(70, 54, 18), GW_TEXT);
    sbc_end(t->c);
    if (away.w > 0.0f)
        draw_away(t, r, away, away_z);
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
}
