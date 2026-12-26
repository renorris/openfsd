/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's window: GLFW and OpenGL (backend_glfw.c is the only file
 * with platform or GL code). It owns the Nuklear context, turns window
 * events into Nuklear input and draws Nuklear's vertex output.
 *
 * Coordinates are logical units: framebuffer pixels divided by the
 * window's scale (2 on a Retina display, 1.5 at 150 % on Windows), so the
 * UI has the same size everywhere and the font is baked for the real pixel
 * density (sharp text on HiDPI screens).
 *
 * Input between two frames accumulates: gb_wait may run several times
 * before gb_render ends the frame, so the caller can cap the frame rate
 * without losing clicks or keys.
 */
#ifndef OPENFSD_GUI_BACKEND_H
#define OPENFSD_GUI_BACKEND_H

#include <stddef.h>

#include "core/buf.h"
#include "gui/nk.h"

typedef struct gb gb;

/* The fonts, baked from third_party/fonts at the window's pixel density:
 * the interface (Inter, 14), its bold (14), titles (20), small print (12)
 * and the map's data blocks (JetBrains Mono, 12). */
enum { GB_FONT_UI = 0, GB_FONT_BOLD, GB_FONT_TITLE, GB_FONT_SMALL, GB_FONT_MONO, GB_FONTS };

/* Open a window of w x h logical units, never smaller than min_w x min_h.
 * scale > 0 overrides the screen's scale. NULL with a reason in err. */
gb *gb_open(const char *title, int w, int h, int min_w, int min_h, float scale, char *err, size_t err_cap);
void gb_close(gb *b);

struct nk_context *gb_nk(gb *b);
int gb_should_close(const gb *b);
/* Not yet: the user is asked about unsaved changes first. */
void gb_keep_open(gb *b);
/* A font (GB_FONT_*). Valid until the next gb_input_end: a move to a screen
 * of another density bakes them again. */
const struct nk_user_font *gb_font(const gb *b, int which);
void gb_set_title(gb *b, const char *title);
/* Bring the window to the front (restored if minimised) and focus it. */
void gb_focus(gb *b);

/* Push-to-talk keys, for the voice page (voiceset.h). key: every key and
 * mouse button while the window has the focus, kind and code as audio/ptt.h
 * counts them; 1: nothing else is to see this press. away: the focus is gone,
 * and what was held counts as released. Both come from inside gb_wait. */
void gb_on_key(gb *b, int (*key)(void *ud, int kind, unsigned code, int down), void (*away)(void *ud), void *ud);
/* The joysticks there are and their buttons (!= 0: held), whether the window
 * has the focus or not. The first call starts looking for them. */
void gb_joys(void (*each)(void *ud, const char *guid, unsigned nth, const char *name, const unsigned char *buttons,
                          size_t n), void *ud);

/* Wait up to timeout_ms for window events (0: only those pending). Returns
 * how many arrived since the last frame (input, resize, focus, refresh). */
unsigned gb_wait(gb *b, int timeout_ms);

/* The window's size in logical units, and its scale. */
void gb_size(const gb *b, float *w, float *h, float *scale);
/* Seconds since gb_open. */
double gb_time(void);

/* The shortcut pressed for this frame (input.h: GK_*, a letter, a digit),
 * with the keys held (GK_MOD_*), or 0. After gb_input_end. */
int gb_chord(const gb *b, int *mods);
/* For tests: click on what says this on the next frame that is drawn, "2:TEXT"
 * on the second of them from the top. Like a person: the events take the
 * window's way, and what is out of view cannot be hit (the log says so). */
void gb_press(gb *b, const char *text);
/* The next file the user dropped on the window (its path, UTF-8): 1, or 0. */
int gb_dropped(gb *b, char *out, size_t cap);

/* End the input of this frame: call before building the UI. */
void gb_input_end(gb *b);
/* Draw the frame Nuklear holds, show it and open the next frame's input.
 * With shot != NULL, also append a PNG of the frame to it (0, or -1). */
int gb_render(gb *b, buf *shot);
/* How long the last gb_render took, in seconds, when the processor draws the
 * window because Windows has no graphics driver; 0 with one. */
double gb_soft_s(const gb *b);

#endif
