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
void navigation_data(void);           /* sbxui_nav.c */
void several_airports(const char *shots); /* sbxui_places.c */
void many_airports(const char *shots); /* sbxui_world.c */
void manual_lesson(const char *shots); /* sbxui_manual.c */
void draw_routes(const char *shots);   /* sbxui_draw.c */
void navigation_pictures(const char *shots); /* the manual's */
void navigation_plans(const char *shots); /* sbxui_fms.c */
void navigation_page(const char *shots);  /* sbxui_fms.c */
void control_frame(const char *shots);  /* sbxui_frame.c */
void the_wind(const char *shots);     /* sbxui_wind.c */
void the_clearance(const char *shots); /* sbxui_clear.c */
void panel_of_one(const char *shots);         /* sbxui_panel.c */
void the_map(const char *shots);      /* sbxui_map.c */
void routes_to_begin_on(const char *shots); /* sbxui_along.c */
void anything(void);                  /* sbxui_any.c */
void at_the_wrong_moment(void);       /* sbxui_moment.c */
void presses(void);                   /* sbxui_press.c */
void it_takes_a_while(const char *shots); /* sbxui_busy.c */

int control_in_line(void);            /* sbxui.c: the list, the panel or the page of the tab Control that is shown, the same */
int editor_in_line(const char *begin_title); /* sbxui.c: equal columns, equal margins */
#endif
