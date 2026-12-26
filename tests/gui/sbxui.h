/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The parts of the sweatbox window's test (sbxui.c), a file for each tab with
 * an editor. shots: a directory for pictures, or NULL. */
#ifndef OPENFSD_TESTS_GUI_SBXUI_H
#define OPENFSD_TESTS_GUI_SBXUI_H

void airport_tab(const char *shots);  /* sbxui_apt.c */
void scenario_tab(const char *shots); /* sbxui_air.c */
void nothing_lost(const char *shots); /* sbxui_lost.c */
void xplane_page(const char *shots);   /* sbxui_xp.c */
void manual_lesson(const char *shots); /* sbxui_manual.c */
void anything(void);                  /* sbxui_any.c */

#endif
