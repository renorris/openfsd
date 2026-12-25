/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* X-Plane's airports in the airport builder (ui_sbxapt.c): the page where one
 * is found, looked at and taken, and what the file has of it as a background
 * to trace over. The data is the user's own file (xpdata.h). */
#ifndef OPENFSD_GUI_UI_SBXAPTXP_H
#define OPENFSD_GUI_UI_SBXAPTXP_H

#include "gui/edkit.h"
#include "gui/sbxcanvas.h"
#include "gui/xpdata.h"

#define F_XP_FIND 120 /* its field; the tab has those below 100, and its apply() gives this one to sxp_find */

typedef struct sxp sxp;
sxp *sxp_new(sbw *w, edk *k); /* NULL: no memory */
void sxp_free(sxp *x);

/* The page is brought up: with the file of the last time, or one that is found. */
void sxp_show(sxp *x);
void sxp_find(sxp *x, const char *text);
/* Draw it. not_behind: why the airport it shows (sxp_made) cannot go behind the
 * one that is open, NULL if it can. */
enum { SXP_STAY = 0, SXP_BACK, SXP_USE, SXP_BEHIND };
int sxp_page(sxp *x, struct nk_rect r, const char *not_behind);
double sxp_next(const sxp *x, double now); /* when to draw again, < 0 never */
/* The airport it shows, NULL: none yet. After SXP_USE and SXP_BEHIND, take it from sxp_data. */
const xpd_result *sxp_made(const sxp *x);
xpd *sxp_data(sxp *x);
const sbc *sxp_map(const sxp *x);

/* The background: owns the data. */
typedef struct {
    aptdat_airport a;
    int there;
    int routes;       /* its taxi routes too: they are not what the airport over it was made of */
} sxb;
void sxb_set(sxb *b, aptdat_airport *a, int routes); /* moves it in; NULL: none */
/* On the map, between sbc_begin and sbc_end. d: the airport over it, NULL none:
 * its own pavement and stands are not drawn a second time. */
void sxb_draw(const aptdat_airport *a, int routes, sbc *c, const sbx_apt *d, int names);

#endif
