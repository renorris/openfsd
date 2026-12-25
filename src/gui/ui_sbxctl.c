/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab of the sweatbox window (sbxwin.h). */
#include <stdlib.h>

#include "gui/sbxcanvas.h"
#include "gui/sbxwin.h"

typedef struct {
    sbw *w;
    sbc *c;
    uint32_t apt_gen;
} ctl;

static void *ctl_open(sbw *w)
{
    ctl *t = calloc(1, sizeof *t);
    if (t == NULL)
        return NULL;
    t->w = w;
    t->c = sbc_new();
    if (t->c == NULL) {
        free(t);
        return NULL;
    }
    return t;
}

static void ctl_close(void *p)
{
    ctl *t = p;
    sbc_free(t->c);
    free(t);
}

static void ctl_frame(void *p, const sbw_frame *f)
{
    ctl *t = p;
    uint32_t gen;
    const sbx_apt *a = sbw_apt(t->w, SBW_APT_SESSION, &gen);
    if (gen != t->apt_gen) {
        t->apt_gen = gen;
        (void)sbc_airport(t->c, a);
    }
    sbc_begin(t->c, f->ctx, f->area, f->f, f->scale, f->now, f->live);
    sbc_end(t->c);
}

const sbw_tab sbx_tab_control = {"Control", ctl_open, ctl_close, ctl_frame, NULL, NULL, NULL, NULL, NULL};
