/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab: aircraft that begin on a route, for the form (ui_sbxadd.c) and the map (ui_sbxmap.c). The command that would add
 * them is carried out in the window's own simulation first (sbxtry.h): the map shows its route, who comes and how high they are,
 * before anybody presses "Add". The callsigns and types that came out of that go into the command, so the server adds the same
 * ones. A click on the route on the map says where the aircraft begins. */
#include "gui/ui_sbxnav.h"

#include <math.h>
#include <string.h>

#define AGAIN_S 1.0        /* the others have flown on: is there still room? */
#define TYPED_S 0.6        /* so long nothing was typed: then the map goes there */
#define REACH 16.0         /* so near to the route a click is on it */
#define SNAP 8.0           /* and so near to a fix it is that fix */
#define CONF_USED "add.routes"

/* ---- the command, tried ---------------------------------------------------------------------- */

/* What the callsigns and types were chosen for. */
static void wanted(const sba_form *f, char *out, size_t cap)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_u64(&s, (uint64_t)f->count);
    gm_str_putc(&s, ' ');
    gm_str_puts(&s, f->fits ? "-" : f->type);
    gm_str_putc(&s, ' ');
    gm_str_u64(&s, f->fits ? 99u : (uint64_t)f->kind);
    gm_str_putc(&s, ' ');
    gm_str_puts(&s, f->route);
}

static int taken(const ctl *t, const char *names)
{
    size_t i;
    for (i = 0; names[0] != '\0' && i < t->v->nac; i++)
        if (sba_named(names, t->v->ac[i].callsign) >= 0)
            return 1;
    return 0;
}

static void names_of(const sbt_adds *a, char *out, size_t cap)
{
    size_t i;
    gm_str s;
    gm_str_init(&s, out, cap);
    for (i = 0; i < a->n; i++) {
        gm_str_puts(&s, i > 0 ? "," : "");
        gm_str_puts(&s, a->ac[i].callsign);
        gm_str_putc(&s, '/');
        gm_str_puts(&s, a->ac[i].type);
    }
}

void ctl_along_new(ctl *t)
{
    t->nav->along.line[0] = t->nav->along.names[0] = t->nav->along.names_for[0] = '\0';
}

int ctl_along(ctl *t)
{
    nav_along *a = &t->nav->along;
    const sba_form *f = &t->add;
    char line[SBX_LINE_MAX + 2u], want[sizeof a->names_for];
    double age = t->f->now - a->at;
    wanted(f, want, sizeof want);
    if (strcmp(want, a->names_for) != 0 || taken(t, a->names))
        a->names[0] = '\0';
    a->shows = 0;
    if (!sba_route_line(f, "", a->command, sizeof a->command))
        return a->is = -2;
    if (f->route[0] == '\0' || t->nav->set == NULL || !sbxc_has_nav(t->s))
        return a->is = -1;
    if (!sba_route_line(f, a->names, line, sizeof line))
        gw_copy(line, sizeof line, a->command); /* no room for the names: the server chooses them */
    if (strcmp(line, a->line) != 0 || t->v->nac != a->others || age < 0.0 || age > AGAIN_S) {
        a->is = sbt_add(t->nav->tries, t->v->ac, t->v->nac, line, &a->adds);
        a->at = t->f->now;
        a->others = t->v->nac;
        if (a->is > 0 && a->names[0] == '\0') {
            names_of(&a->adds, a->names, sizeof a->names);
            gw_copy(a->names_for, sizeof a->names_for, want);
            if (!sba_route_line(f, a->names, line, sizeof line))
                gw_copy(line, sizeof line, a->command);
        }
        gw_copy(a->line, sizeof a->line, line);
        if (a->is > 0)
            sbt_plan(&a->adds.fms, &a->plan);
    }
    if (a->is > 0) {
        gw_copy(a->command, sizeof a->command, a->line);
        a->shows = 1;
    }
    return a->is;
}

/* ---- the map ------------------------------------------------------------------------------------ */

/* So far along the route as a place in the window. */
static sbv_xy along_at(const ctl *t, const sbx_along *w, double nm)
{
    size_t i;
    sbv_xy a, b;
    double k;
    for (i = 1; i + 1u < w->n && w->p[i].nm < nm; i++) {}
    a = sbc_xy(t->c, w->p[i - 1u].pos);
    b = sbc_xy(t->c, w->p[i].pos);
    k = w->p[i].nm > w->p[i - 1u].nm ? (nm - w->p[i - 1u].nm) / (w->p[i].nm - w->p[i - 1u].nm) : 0.0;
    k = k < 0.0 ? 0.0 : k > 1.0 ? 1.0 : k;
    a.x += k * (b.x - a.x);
    a.y += k * (b.y - a.y);
    return a;
}

/* The place on the route under the mouse: miles along it. 0: the mouse is not on it. */
static int under_mouse(const ctl *t, const sbx_along *w, sbv_xy m, double *nm)
{
    const double ppf = sbc_view(t->c)->ppf;
    double best = REACH, fix = SNAP, d, k;
    size_t i;
    for (i = 1; i < w->n; i++) {
        d = sbv_dist(m, sbc_xy(t->c, w->p[i - 1u].pos), sbc_xy(t->c, w->p[i].pos), &k) * ppf;
        if (d >= best)
            continue;
        best = d;
        *nm = w->p[i - 1u].nm + k * (w->p[i].nm - w->p[i - 1u].nm);
    }
    for (i = 0; i < w->n && best < REACH; i++) {
        sbv_xy q = sbc_xy(t->c, w->p[i].pos);
        if (w->p[i].name[0] == '\0' || w->p[i].nm < w->least || (d = hypot(q.x - m.x, q.y - m.y) * ppf) >= fix)
            continue;
        fix = d;
        *nm = w->p[i].nm;
    }
    return best < REACH;
}

/* The place in words: "10 NM before LUMIX". */
void ctl_along_words(const char *place, char *out, size_t cap)
{
    char name[12];
    double nm;
    if (cap > 0)
        out[0] = '\0';
    if (!sba_place_parts(place, name, &nm))
        return;
    if (name[0] == '\0')
        (void)text_snprintf(out, cap, T(gui_sweatbox_add_share), nm);
    else if (nm > -0.5 && nm < 0.5)
        (void)text_snprintf(out, cap, T(gui_sweatbox_add_over), name);
    else
        (void)text_snprintf(out, cap, nm < 0.0 ? T(gui_sweatbox_add_before) : T(gui_sweatbox_add_after), fabs(nm), name);
}

void ctl_along_click(ctl *t)
{
    const nav_along *a = &t->nav->along;
    const sbx_along *w = &a->adds.way;
    sbc_mouse m = sbc_mouse_of(t->c);
    char place[SBA_PLACE], name[12], z[64];
    double nm = 0.0, back;
    size_t i;
    if (!a->shows || !m.over || w->n < 2u || !under_mouse(t, w, m.at, &nm) || sba_place_at(w, nm, place) != 0)
        return;
    (void)sba_place_parts(place, name, &back);
    for (i = 0; i < w->n && strcmp(w->p[i].name, name) != 0; i++) {}
    ctl_along_words(place, z, sizeof z);
    if (i < w->n)
        sbc_symbol(t->c, SBC_OVER, along_at(t, w, w->p[i].nm + back), SBC_RING, 9.0f, 2.0f, GW_ACCENT);
    ctl_beside(t, z, GW_TEXT);
    if (m.click) {
        gw_copy(t->add.place, sizeof t->add.place, place);
        gw_copy(t->nav->along.looked, sizeof t->nav->along.looked, place); /* it is in view */
    }
}

/* The map goes where they are, once for each route and place, when the first of them and its next fixes cannot be seen. */
void ctl_along_look(ctl *t)
{
    nav_along *a = &t->nav->along;
    const sbv_view *v = sbc_view(t->c);
    sbx_pt p[SBT_NEW + 4u];
    size_t i, n = 0, k;
    int seen = 1;
    if (strcmp(a->looked_route, t->add.route) != 0) {
        gw_copy(a->looked_route, sizeof a->looked_route, t->add.route);
        a->looked[0] = '?';
        a->looked[1] = '\0';
        a->typed_at = t->f->now;
    }
    if (!a->shows || strcmp(a->looked, t->add.place) == 0 || t->f->now - a->typed_at < TYPED_S)
        return;
    gw_copy(a->looked, sizeof a->looked, t->add.place);
    for (i = 0; i < a->adds.n; i++)
        p[n++] = a->adds.ac[i].pos;
    for (i = k = 0; i < a->adds.way.n && k < 2u; i++) /* and what is next */
        if (a->adds.way.p[i].nm > a->adds.way.at && a->adds.way.p[i].name[0] != '\0') {
            p[n++] = a->adds.way.p[i].pos;
            k++;
        }
    for (i = 0; i < n; i++) {
        double x, y;
        if (i > 0 && i < a->adds.n)
            continue; /* the first of them, and what is next */
        sbv_screen(v, sbc_xy(t->c, p[i]), &x, &y);
        seen &= x > (double)v->x + 50.0 && x < (double)(v->x + v->w) - 50.0 && y > (double)v->y + 90.0 && y < (double)(v->y + v->h) - 40.0;
    }
    if (seen && v->ppf * SBV_FT_PER_NM > 2.0)
        return;
    if (t->apt != NULL && sbx_apt_centre(t->apt, &p[n]) == 0 && sbx_dist_nm(p[n], p[0]) < 250.0)
        n++;
    sbc_fit_points(t->c, p, n);
}

/* ---- routes used before --------------------------------------------------------------------------- */

int ctl_along_used(const ctl *t, int i, char *out, size_t cap) { return sba_used_at(sbw_conf(t->w, CONF_USED), i, out, cap); }

void ctl_along_keep(ctl *t)
{
    static char list[2001]; /* as long as a setting can be */
    gw_copy(list, sizeof list, sbw_conf(t->w, CONF_USED));
    sba_used_put(list, sizeof list, t->add.route);
    sbw_conf_set(t->w, CONF_USED, list);
}
