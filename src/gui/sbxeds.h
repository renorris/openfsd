/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Inside the sweatbox window's editor tabs, for the tests: the documents and
 * the maps behind what is on the screen. t: sbw_tab_state. */
#ifndef OPENFSD_GUI_SBXEDS_H
#define OPENFSD_GUI_SBXEDS_H

#include "gui/airedit.h"
#include "gui/aptedit.h"
#include "gui/edkit.h"
#include "gui/sbxcanvas.h"
#include "gui/ui_sbxaptxp.h"

const ape *sbx_apt_model(const void *t); /* ui_sbxapt.c */
const sbc *sbx_apt_map(const void *t);
const sxb *sbx_apt_behind(const void *t); /* X-Plane's data behind it */
sxp *sbx_apt_xplane(const void *t);       /* ... and the page with it, NULL: never looked at */
const aed *sbx_air_model(const void *t); /* ui_sbxair.c */
const sbc *sbx_air_map(const void *t);
const edk *sbx_apt_kit(const void *t);
const edk *sbx_air_kit(const void *t);
const char *sbw_file_dir(const sbw *w); /* ui_sbx.c: where the file dialog is, NULL: it is not open */

#endif
