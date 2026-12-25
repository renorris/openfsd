/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Scenario tab of the sweatbox window (sbxwin.h). */
#include <stdlib.h>

#include "gui/sbxwin.h"

typedef struct {
    sbw *w;
} air_tab;

static void *air_open(sbw *w)
{
    air_tab *t = calloc(1, sizeof *t);
    if (t != NULL)
        t->w = w;
    return t;
}

static void air_close(void *t) { free(t); }

static void air_frame(void *t, const sbw_frame *f)
{
    static const char z[] = "The scenario editor is not in this build yet.";
    (void)t;
    gw_text(nk_window_get_canvas(f->ctx), f->area.x + (f->area.w - gw_text_w(f->f->ui, z)) / 2.0f,
            f->area.y + f->area.h / 2.0f, z, f->f->ui, GW_DIM);
}

const sbw_tab sbx_tab_scenario = {"Scenario", air_open, air_close, air_frame, NULL, NULL, NULL, NULL, NULL, NULL};
