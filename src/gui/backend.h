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

/* Open a window of w x h logical units. scale > 0 overrides the screen's
 * scale. NULL with a reason in err. */
gb *gb_open(const char *title, int w, int h, float scale, char *err, size_t err_cap);
void gb_close(gb *b);

struct nk_context *gb_nk(gb *b);
int gb_should_close(const gb *b);

/* Wait up to timeout_ms for window events (0: only those pending). Returns
 * how many arrived since the last frame (input, resize, focus, refresh). */
unsigned gb_wait(gb *b, int timeout_ms);

/* The window's size in logical units, and its scale. */
void gb_size(const gb *b, float *w, float *h, float *scale);
/* Seconds since gb_open. */
double gb_time(void);

/* End the input of this frame: call before building the UI. */
void gb_input_end(gb *b);
/* Draw the frame Nuklear holds, show it and open the next frame's input.
 * With shot != NULL, also append a PNG of the frame to it (0, or -1). */
int gb_render(gb *b, buf *shot);

#endif
