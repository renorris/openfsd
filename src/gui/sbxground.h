/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The ground of a session, for the sweatbox window: the layouts of its airports
 * as they came, read; and this computer's X-Plane, whose airports the airport
 * editor lists. No window code.
 */
#ifndef OPENFSD_GUI_SBXGROUND_H
#define OPENFSD_GUI_SBXGROUND_H

#include "client/sweatbox.h"
#include "gui/xpdata.h"

typedef struct sbg sbg;
sbg *sbg_new(const char *dir); /* where X-Plane's list is kept (xpd_new). NULL: no memory */
void sbg_free(sbg *g);

/* The layout of this airport of the session, "" the primary one. NULL: it is not there (yet), or cannot be read. *gen: another
 * number for another layout of any airport, 0 without one. The pointer is good until sbg_poll. */
const sbx_apt *sbg_apt(sbg *g, const sbxc *x, const char *icao, uint32_t *gen);
int sbg_bad(const sbg *g, const char *icao); /* it came, and cannot be read */

/* X-Plane's airports, for the airport editor alone. The first call lists the file of the last time, else the newest that is found here;
 * the others do nothing. */
void sbg_xplane_start(sbg *g, const char *last);
xpd *sbg_xplane(const sbg *g);
/* This computer has no file of X-Plane that is known, and it was looked for. */
int sbg_none(const sbg *g);

/* Often: what the reading has done, and layouts that are gone. 1 when there is something else to see now. */
int sbg_poll(sbg *g, const sbxc *x);

#endif
