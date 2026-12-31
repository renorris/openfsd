/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab: the airports of the session under the window. Which one the map is at, which one everything else is about
 * (ctl.apt), how the map goes to another one, and that the server hears where somebody looks. This is the one file that tells the
 * map (sbxcanvas.h) which airports there are. See ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"

#include <math.h>
#include <string.h>

#include "sweatbox/cmd.h"

#define REST_S 0.5       /* the map is at rest: nobody scrolls on from there */
#define FIT_FRAMES 4     /* the form for the first aircraft opens a moment after the airport came, and takes a part of the map */
#define GO_S 40.0        /* so long the map waits for an airport that is asked for: the server may have to fetch it first */
#define LOOK_NM 40.0     /* who sees more than this does not look at one airport, */
#define CLOSE_NM 6.0     /* a picture of the whole airport shows an aircraft this close to it, or nearly */
#define NEAR_NM 3.0      /* and nobody at one that is farther from the middle */

static int same(const char *a, const char *b)
{
    for (; *a != '\0' && *b != '\0'; a++, b++)
        if ((*a >= 'a' && *a <= 'z' ? *a - 'a' + 'A' : *a) != (*b >= 'a' && *b <= 'z' ? *b - 'a' + 'A' : *b))
            return 0;
    return *a == *b;
}

const char *ctl_airport_of(const ctl *t, const v2_sbx_aircraft *a)
{
    return a != NULL && a->at[0] != '\0' ? a->at : t->s != NULL ? t->s->icao : "";
}

const char *ctl_airport_name(const ctl *t, const char *icao)
{
    const sbxc_airport *a = sbxc_airport_of(sbw_box(t->w), icao);
    if (a != NULL && a->r.name[0] != '\0')
        return a->r.name;
    return a != NULL && t->apt != NULL && same(t->apt->icao, icao) ? t->apt->name : "";
}

int ctl_airports_known(const ctl *t) { return t->v->server.max_airports > 0; }

const sbxc_airport *ctl_airport_named(const ctl *t, const char *name)
{
    size_t i;
    for (i = 0; i < t->v->nairports && name[0] != '\0'; i++) {
        const sbxc_airport *a = &t->v->airports[i];
        if (same(a->r.icao, name) || (a->r.file[0] != '\0' && same(a->r.file, name)) || (i == 0 && t->s != NULL && same(t->s->airport, name)))
            return a;
    }
    return NULL;
}

int ctl_airport_here(const ctl *t, const char *name)
{
    const sbxc_airport *a = ctl_airport_named(t, name);
    return a != NULL && a->file != NULL;
}

void ctl_ground_go(ctl *t, const char *name)
{
    gw_copy(t->ground.go, sizeof t->ground.go, name);
    t->ground.go_since = t->now;
    t->ground.there = 0;
}

void ctl_ground_told(ctl *t, const char *line)
{
    size_t n = strcspn(line, " ");
    const sbx_cmd *c = sbx_cmd_find(line, n);
    const char *name = line + n + strspn(line + n, " ");
    char z[sizeof t->ground.go];
    if (t->v == NULL || !((c != NULL && strcmp(c->name, "airport") == 0) || (n == 6u && memcmp(line, "center", n) == 0)) || name[0] == '\0')
        return;
    gw_copy(z, sizeof z, name);
    for (n = strlen(z); n > 0 && z[n - 1u] == ' '; n--)
        z[n - 1u] = '\0';
    if (n > 4u && same(z + n - 4u, " off")) /* it runs by itself from now on */
        return;
    ctl_ground_go(t, z);
    gw_copy(t->ground.sent, sizeof t->ground.sent, strlen(z) < sizeof t->ground.sent ? z : "");
}

/* ---- what the map draws -------------------------------------------------------------------- */

static double nm(const ctl *t, float px) { return sbc_view(t->c)->ppf > 0.0 ? (double)px / sbc_view(t->c)->ppf / SBV_FT_PER_NM : 0.0; }
static double across_nm(const ctl *t) { return nm(t, sbc_view(t->c)->w); }

static sbx_pt middle(const ctl *t)
{
    const sbv_view *v = sbc_view(t->c);
    sbv_xy m;
    m.x = v->cx;
    m.y = v->cy;
    return sbc_pt(t->c, m);
}

/* What stands below the code of an airport that is seen from far away. NULL: nothing happens there. */
static const char *ring_text(const v2_sbx_airport *a, char *z, size_t cap)
{
    const int n = (int)a->aircraft, in = (int)a->inbound, works = a->worked || a->primary;
    z[0] = '\0';
    if (works && n > 0)
        (void)text_snprintf(z, cap, TN(gui_sweatbox_map_ring_aircraft, n), n);
    else if (!works && a->waiting > 0) /* one that somebody told something there: how many is said anyway */
        return z;
    else if (!works && in > 0)
        (void)text_snprintf(z, cap, TN(gui_sweatbox_map_ring_alone_inbound, in), in);
    else if (!works && n > 0)
        gw_copy(z, cap, T(gui_sweatbox_map_ring_alone));
    return works || z[0] != '\0' ? z : NULL;
}

/* There is no airport on the map any more. */
static void clear(ctl *t)
{
    if (sbc_airports(t->c) == 0)
        return;
    ctl_way_free(t);
    t->plan_line[0] = '\0';
    t->planned = 0;
    t->marks_gen = 0;
    (void)sbc_airport(t->c, NULL);
}

/* The map has the airports of the session, the first one first. A layout is laid out once, one in a frame, so that no frame takes long. */
static void keep_map(ctl *t)
{
    const sbxc_view *v = t->v;
    const size_t n = t->s != NULL ? v->nairports : 0;
    size_t i;
    int laid = 0;
    if (n == 0 || strcmp(sbc_airport_no(t->c, 0), v->airports[0].r.icao) != 0 || (n == 1u && v->airports[0].file == NULL))
        clear(t);
    for (i = sbc_airports(t->c); i-- > 1u;) { /* the session has left it */
        const char *icao = sbc_airport_no(t->c, i);
        if (sbxc_airport_of(sbw_box(t->w), icao) != NULL)
            continue;
        ctl_way_leave(t, icao);
        sbc_airport_drop(t->c, icao);
    }
    for (i = 0; i < n; i++) {
        const sbxc_airport *a = &v->airports[i];
        const int placed = a->r.lat_e7 != 0 || a->r.lon_e7 != 0;
        const sbx_apt *d;
        uint32_t gen;
        char z[96];
        if (n > 1u && (placed || a->file != NULL)) {
            sbx_pt at;
            at.lat = a->r.lat_e7 * 1e-7;
            at.lon = a->r.lon_e7 * 1e-7;
            sbc_ring(t->c, a->r.icao, at, ring_text(&a->r, z, sizeof z), (int)a->r.waiting, a->file == NULL);
        } else if (n > 1u && i == 0 && sbc_airports(t->c) == 0) /* it stays the first one, whichever is laid out first */
            (void)sbc_airport_put(t->c, a->r.icao, NULL, 0);
        if (a->file == NULL || sbc_airport_gen(t->c, a->r.icao) == a->gen)
            continue;
        if (laid) {
            t->ground.more = 1;
            continue;
        }
        d = sbw_airport(t->w, a->r.icao, &gen);
        if (d == NULL && n == 1u) { /* it cannot be read */
            clear(t);
            continue;
        }
        ctl_way_leave(t, a->r.icao);
        (void)sbc_airport_put(t->c, a->r.icao, d, a->gen);
        laid = 1;
    }
}

/* All of an airport of the session on the map, which is at that one then. */
static void show(ctl *t, const char *icao)
{
    sbc_about(t->c, icao);
    sbc_fit_airport(t->c);
    sbc_about(t->c, "");
}

void ctl_ground_fit(ctl *t) { sbc_fit_airport(t->c); }

/* The map at an airport that was asked for. Where it is may be known before its layout is here: then the map is there already. */
static void arrive(ctl *t)
{
    ctl_ground *g = &t->ground;
    const sbxc_airport *a = ctl_airport_named(t, g->go);
    const int here = a != NULL && a->file != NULL && sbc_airport_gen(t->c, a->r.icao) == a->gen;
    if (g->go[0] == '\0')
        return;
    if (a != NULL && !g->there && (here || (t->v->nairports > 1 && (a->r.lat_e7 != 0 || a->r.lon_e7 != 0)))) {
        show(t, a->r.icao);
        g->there = 1;
        if (t->sel != 0 && !same(ctl_airport_of(t, ctl_sel(t)), a->r.icao)) /* the panel is about somebody elsewhere */
            ctl_select(t, 0, 0);
    }
    if (here && same(sbc_at(t->c), a->r.icao))
        g->fit = FIT_FRAMES;
    if (here || (t->now - g->go_since > GO_S && t->wait.what != WAIT_AIRPORT)) /* the server is still at it */
        g->go[0] = '\0';
}

int ctl_ground_bring(ctl *t, const v2_sbx_aircraft *a, int seen)
{
    const char *icao = ctl_airport_of(t, a);
    const sbxc_airport *to = sbxc_airport_of(sbw_box(t->w), icao);
    sbx_pt p[2];
    if (a == NULL || to == NULL || t->v->nairports < 2 || (same(icao, t->ground.at) && across_nm(t) < LOOK_NM) || (seen && !a->on_ground))
        return 0;
    p[0].lat = to->r.lat_e7 / 1e7;
    p[0].lon = to->r.lon_e7 / 1e7;
    p[1].lat = a->lat_e7 / 1e7;
    p[1].lon = a->lon_e7 / 1e7;
    if (a->on_ground || (to->r.lat_e7 == 0 && to->r.lon_e7 == 0) || gm_dist_nm(p[0].lat, p[0].lon, p[1].lat, p[1].lon) < CLOSE_NM)
        ctl_ground_go(t, icao);
    else {
        t->ground.go[0] = '\0';
        show(t, to->r.icao);
        sbc_fit_points(t->c, p, 2);
    }
    return 1;
}

/* The airport in the middle of the map: one of the session, else the one that the server finds there. "" none. 0: it has not answered yet. */
static int looked_at(const ctl *t, char out[8])
{
    const sbx_pt mid = middle(t);
    const v2_sbx_found *x;
    const v2_sbx_hit *e;
    const char *of = "";
    char place[40];
    double best = NEAR_NM;
    size_t i;
    out[0] = '\0';
    if (across_nm(t) <= 0.0 || across_nm(t) >= LOOK_NM)
        return 1;
    for (i = 0; i < t->v->nairports; i++) {
        const v2_sbx_airport *a = &t->v->airports[i].r;
        const double d = gm_dist_nm(mid.lat, mid.lon, a->lat_e7 / 1e7, a->lon_e7 / 1e7);
        if (d < best) {
            best = d;
            gw_copy(out, 8, a->icao);
        }
    }
    if (out[0] != '\0')
        return 1;
    (void)text_snprintf(place, sizeof place, "@%.3f,%.3f", mid.lat, mid.lon);
    sbw_find(t->w, SBW_FIND_HERE, place);
    x = sbxc_found(sbw_box(t->w), SBW_FIND_HERE, &of);
    if (x == NULL || x->coming || strcmp(of, place) != 0)
        return 0;
    e = spl_looks_at(x, mid, across_nm(t));
    if (e != NULL)
        gw_copy(out, 8, e->icao);
    return 1;
}

/* The server hears which airport somebody looks at, once the map is at rest there: then it is loaded, and what is said without an
 * airport is meant there. */
static void look(ctl *t)
{
    ctl_ground *g = &t->ground;
    const sbv_view *v = sbc_view(t->c);
    char to[8], line[24];
    gm_str s;
    if (!ctl_airports_known(t) || !t->can || t->desk != DESK_SHUT || t->apt == NULL)
        return;
    if (v->cx != g->cx || v->cy != g->cy || v->ppf != g->ppf || g->rest_at <= 0.0) {
        g->cx = v->cx;
        g->cy = v->cy;
        g->ppf = v->ppf;
        g->rest_at = t->now;
        g->looked = 0;
    }
    if (g->looked || t->now - g->rest_at < REST_S || t->f->ctx->input.mouse.buttons[NK_BUTTON_LEFT].down)
        return;
    if (!looked_at(t, to))
        return;
    g->looked = 1;
    if (to[0] == '\0' || same(to, g->sent) ||
        (g->sent[0] == '\0' && same(to, t->v->at[0] != '\0' ? t->v->at : t->s->icao))) /* it begins where they were last, or with the first one */
        return;
    gw_copy(g->sent, sizeof g->sent, to);
    gm_str_init(&s, line, sizeof line);
    gm_str_puts(&s, "center ");
    gm_str_puts(&s, to);
    ctl_quietly(t, line);
}

void ctl_ground_frame(ctl *t)
{
    ctl_ground *g = &t->ground;
    const v2_sbx_aircraft *sel;
    const uint32_t id = t->s != NULL ? t->s->id : 0;
    char was[8];
    if (id != g->session) { /* another session is another world */
        char go[sizeof g->go];
        const double since = g->go_since;
        gw_copy(go, sizeof go, g->session == 0 ? g->go : ""); /* a session that begins with this airport */
        memset(g, 0, sizeof *g);
        gw_copy(g->go, sizeof g->go, go);
        g->go_since = since;
        g->session = id;
        clear(t);
    }
    g->more = 0;
    sbw_find(t->w, SBW_FIND_GO, ""); /* who still looks says so again in this frame */
    sbw_find(t->w, SBW_FIND_ROUTE, "");
    sbw_find(t->w, SBW_FIND_HERE, "");
    keep_map(t);
    if (t->s == NULL) {
        sbw_at(t->w, "");
        t->icao[0] = '\0';
        t->apt = NULL;
        t->apt_gen = 0;
        return;
    }
    gw_copy(was, sizeof was, g->at);
    if (!same(g->first, t->s->icao)) {
        if ((g->first[0] != '\0' || t->v->nairports > 1) && g->go[0] == '\0')
            ctl_ground_go(t, t->s->icao);
        if (g->first[0] == '\0' && t->menu == MENU_PLACES) /* it asked for the first one, and there it is */
            t->menu = MENU_SHUT;
        gw_copy(g->first, sizeof g->first, t->s->icao);
    }
    arrive(t);
    sel = ctl_sel(t);
    gw_copy(g->at, sizeof g->at, sbc_at(t->c)[0] != '\0' ? sbc_at(t->c) : t->v->nairports > 0 ? t->v->airports[0].r.icao : "");
    if (t->side != SIDE_ADD || !same(was, g->at) || sbxc_airport_of(sbw_box(t->w), g->form) == NULL)
        g->form[0] = '\0'; /* the map went somewhere else: so does the form */
    gw_copy(t->icao, sizeof t->icao, t->side == SIDE_ADD ? (g->form[0] != '\0' ? g->form : g->at) : sel != NULL ? ctl_airport_of(t, sel) : g->at);
    sbw_at(t->w, t->icao);
    t->apt = sbc_apt(t->c, t->icao);
    t->apt_gen = t->apt != NULL ? sbc_airport_gen(t->c, t->icao) : 0;
    if (g->fit) {
        show(t, g->at);
        g->fit--;
    }
    look(t);
}
