/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Airport tab of the sweatbox window (sbxwin.h). */
#include <stdlib.h>

#include "gui/sbxwin.h"

typedef struct {
    sbw *w;
} apt_tab;

static void *apt_open(sbw *w)
{
    apt_tab *t = calloc(1, sizeof *t);
    if (t != NULL)
        t->w = w;
    return t;
}

static void apt_close(void *t) { free(t); }

static void apt_frame(void *t, const sbw_frame *f)
{
    static const char z[] = "The airport editor is not in this build yet.";
    (void)t;
    gw_text(nk_window_get_canvas(f->ctx), f->area.x + (f->area.w - gw_text_w(f->f->ui, z)) / 2.0f,
            f->area.y + f->area.h / 2.0f, z, f->f->ui, GW_DIM);
}

const sbw_tab sbx_tab_airport = {"Airport", apt_open, apt_close, apt_frame, NULL, NULL, NULL, NULL, NULL};
