/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab: all airports of the world as circles on the map, a layer that can be switched off. Where they are comes from the server
 * (sbxc_want_places), what has room at a scale from sbxdots.h. See ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CONF_ON "map.airports"
#define NEAR_BY 150.0        /* a map so many miles wide, or less, has circles of full size, */
#define FAR_OFF 1200.0       /* and from here on small ones */
#define GAP 3.5              /* units between two of them at least, */
#define GAP_FAR 6.5          /* and between small ones: else a country full of airports is grey */

/* By size (V2_SBX_PLACE_*): the more there is at an airport, the easier it is to see. */
static const struct nk_color C_DOT[CTL_DOT_SIZES] = {{70, 82, 98, 255}, {88, 102, 120, 255}, {116, 134, 156, 255}, {150, 170, 194, 255}};

int ctl_dots_on(ctl *t)
{
    ctl_dots *d = &t->dots;
    if (!d->read) { /* at first they are there */
        d->off = strcmp(sbw_conf(t->w, CONF_ON), "0") == 0;
        d->read = 1;
    }
    return !d->off;
}

void ctl_dots_switch(ctl *t)
{
    t->dots.off = ctl_dots_on(t);
    sbw_conf_set(t->w, CONF_ON, t->dots.off ? "0" : "1");
}

void ctl_dots_frame(ctl *t)
{
    ctl_dots *d = &t->dots;
    if (ctl_dots_on(t))
        sbw_want_places(t->w);
    if (d->gen != t->v->places_gen) {
        sdt_free(d->list);
        d->list = t->v->places != NULL ? sdt_new(slice_make(t->v->places, t->v->places_len)) : NULL;
        d->gen = t->v->places_gen;
        d->nseen = 0;
    }
    if (d->list != NULL && ctl_dots_on(t))
        sbc_everywhere(t->c);
}

void ctl_dots_free(ctl *t)
{
    sdt_free(t->dots.list);
    free(t->dots.seen);
    memset(&t->dots, 0, sizeof t->dots);
}

/* One that has room. An airport that is drawn with its runways needs no circle; the ring of another one of the session lies over it. */
static void take(void *ud, const sdt_dot *x)
{
    ctl *t = ud;
    ctl_dots *d = &t->dots;
    if (sbc_is_drawn(t->c, x->code))
        return;
    if (d->nseen == d->cap) {
        const size_t cap = d->cap != 0 ? 2u * d->cap : 1024u;
        sdt_dot *more = realloc(d->seen, cap * sizeof *more);
        if (more == NULL)
            return;
        d->seen = more;
        d->cap = cap;
    }
    d->seen[d->nseen++] = *x;
}

void ctl_dots_draw(ctl *t)
{
    ctl_dots *d = &t->dots;
    const sbv_view *v = sbc_view(t->c);
    const double unit = 1.0 / v->ppf / SBV_FT_PER_NM, wide = (double)v->w * unit, high = (double)v->h * unit;
    double small = log(wide / NEAR_BY) / log(FAR_OFF / NEAR_BY);
    sbv_xy mid;
    size_t i, k, n;
    int size;
    d->nseen = 0;
    if (d->list == NULL || !ctl_dots_on(t) || sbc_airports(t->c) == 0)
        return;
    small = small < 0.0 ? 0.0 : small > 1.0 ? 1.0 : small;
    d->r = (float)(4.0 - 1.8 * small);
    mid.x = v->cx;
    mid.y = v->cy;
    sdt_each(d->list, sbc_pt(t->c, mid), hypot(wide, high) / 2.0 + 10.0 * unit, unit * (2.0 * (double)d->r + GAP + (GAP_FAR - GAP) * small), take, t);
    for (i = 0; i < d->nseen; i += n) { /* as many as there are of one size, one after another, are drawn at once */
        sbx_pt at[256];
        size = d->seen[i].size;
        for (n = 0, k = i; k < d->nseen && n < 256u && d->seen[k].size == size; k++)
            at[n++] = d->seen[k].at;
        size = size < 0 || size >= CTL_DOT_SIZES ? 0 : size;
        sbc_dots(t->c, SBC_GROUND, at, n, d->r, small < 1.0 ? 1.2f : 1.0f, C_DOT[size]);
    }
}

const sdt_dot *ctl_dot_at(const ctl *t, float x, float y)
{
    const ctl_dots *d = &t->dots;
    const sdt_dot *best = NULL;
    double least = fmax((double)d->r + 3.0, 6.0);
    size_t i;
    for (i = 0; i < d->nseen; i++) {
        double sx, sy, off;
        sbv_screen(sbc_view(t->c), sbc_xy(t->c, d->seen[i].at), &sx, &sy);
        off = hypot(sx - (double)x, sy - (double)y);
        if (off <= least) { /* of two the one that lies over the other */
            least = off;
            best = &d->seen[i];
        }
    }
    return best;
}

const char *ctl_dots_lack(const ctl *t, char *z, size_t cap)
{
    const sbxc_view *v = t->v;
    size_t done, all;
    if (t->dots.off || t->dots.list != NULL)
        return "";
    if (sbxc_places_progress(sbw_box(t->w), &done, &all)) {
        if (all == 0)
            return T(gui_sweatbox_map_airports_coming);
        (void)text_snprintf(z, cap, T(gui_sweatbox_map_airports_coming_part), (int)(done * 100u / all));
        return z;
    }
    if (v->source.state == V2_SBX_SOURCE_READY)
        return v->source.places ? T(gui_sweatbox_map_airports_coming) : T(gui_sweatbox_map_airports_old);
    if (ctl_source_lack(t, z, cap) != NULL)
        return ctl_source_lack(t, z, cap);
    return sbw_can_send(t->w) ? T(gui_sweatbox_map_airports_none) : "";
}
