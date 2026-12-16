/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Nuklear (third_party/nuklear) as the GUI client uses it: include this,
 * never nuklear.h, so every file sees the same configuration. The
 * implementation is compiled once, in nk_impl.c, with the vendored
 * libraries' flags.
 *
 *   - fixed-size types from <stdint.h>, malloc for its buffers;
 *   - vertex output (nk_convert) for the OpenGL backend, 32-bit indices
 *     (a busy map has more than 65536 vertices);
 *   - its font baker and the embedded ProggyClean font: no font files;
 *   - no varargs or stdio: the UI formats text with gm_str (model.h).
 */
#ifndef OPENFSD_GUI_NK_H
#define OPENFSD_GUI_NK_H

#define NK_INCLUDE_FIXED_TYPES
#define NK_INCLUDE_DEFAULT_ALLOCATOR
#define NK_INCLUDE_VERTEX_BUFFER_OUTPUT
#define NK_INCLUDE_FONT_BAKING
#define NK_INCLUDE_DEFAULT_FONT
#define NK_UINT_DRAW_INDEX

#include "nuklear.h"

#endif
