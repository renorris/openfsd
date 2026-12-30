/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The layouts of a session's airports, and X-Plane's (sbxground.h). */
#include "gui/sbxground.h"

#include <stdlib.h>
#include <string.h>

#include "gui/model.h"
#include "gui/platform.h"
#include "sweatbox/native.h"

typedef struct layout {
    struct layout *next;
    char icao[8];
    uint32_t gen;
    int ok;
    sbx_apt a;
} layout;

static void copy(char *dst, size_t cap, const char *src)
{
    gm_str s;
    gm_str_init(&s, dst, cap);
    gm_str_puts(&s, src);
}

struct sbg {
    layout *all;
    xpd *xp;
    char file[FL_PATH];  /* the first apt.dat that was found */
    int started;
};

sbg *sbg_new(const char *dir)
{
    sbg *g = calloc(1, sizeof *g);
    if (g == NULL)
        return NULL;
    g->xp = xpd_new(dir);
    if (g->xp == NULL) {
        free(g);
        return NULL;
    }
    return g;
}

static void drop(layout **at)
{
    layout *l = *at;
    *at = l->next;
    if (l->ok)
        sbx_apt_free(&l->a);
    free(l);
}

void sbg_free(sbg *g)
{
    if (g == NULL)
        return;
    while (g->all != NULL)
        drop(&g->all);
    xpd_free(g->xp);
    free(g);
}

const sbx_apt *sbg_apt(sbg *g, const sbxc *x, const char *icao, uint32_t *gen)
{
    const sbxc_airport *p = sbxc_airport_of(x, icao);
    layout *l;
    *gen = 0;
    if (p == NULL || p->file == NULL)
        return NULL;
    for (l = g->all; l != NULL && l->gen != p->gen; l = l->next) {}
    if (l == NULL) {
        l = calloc(1, sizeof *l);
        if (l == NULL)
            return NULL;
        copy(l->icao, sizeof l->icao, p->r.icao);
        l->gen = p->gen;
        l->ok = sbx_airport_read(slice_make(p->file, p->len), &l->a, NULL, NULL) == 0;
        l->next = g->all;
        g->all = l;
    }
    if (!l->ok)
        return NULL;
    *gen = l->gen;
    return &l->a;
}

int sbg_bad(const sbg *g, const char *icao)
{
    const layout *l;
    for (l = g->all; l != NULL && strcmp(l->icao, icao) != 0; l = l->next) {}
    return l != NULL && !l->ok;
}

/* ---- X-Plane -------------------------------------------------------------------------------- */

static void found(void *ud, const char *path)
{
    sbg *g = ud;
    if (g->file[0] == '\0')
        copy(g->file, sizeof g->file, path);
}

void sbg_xplane_start(sbg *g, const char *last)
{
    if (g->started)
        return;
    g->started = 1;
    xpd_find(found, g);
    if (last[0] != '\0' && plat_exists(last, NULL))
        xpd_open(g->xp, last);
    else if (g->file[0] != '\0')
        xpd_open(g->xp, g->file);
}

xpd *sbg_xplane(const sbg *g) { return g->xp; }
int sbg_none(const sbg *g) { return g->started && (xpd_state(g->xp) == XPD_NONE || xpd_state(g->xp) == XPD_FAILED); }

int sbg_poll(sbg *g, const sbxc *x)
{
    const sbxc_view *v = sbxc_get(x);
    layout **l = &g->all;
    size_t i;
    int changed = xpd_poll(g->xp);
    while (*l != NULL) {
        for (i = 0; i < v->nairports && v->airports[i].gen != (*l)->gen; i++) {}
        if (i == v->nairports)
            drop(l);
        else
            l = &(*l)->next;
    }
    return changed;
}
