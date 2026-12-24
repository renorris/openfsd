/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The GUI client's fonts (third_party/fonts): Inter for the interface,
 * JetBrains Mono for the map's data blocks. Compiled in by tools/embed.c,
 * so the client needs no font files; backend_glfw.c bakes them. */
#ifndef OPENFSD_GUI_FONTS_H
#define OPENFSD_GUI_FONTS_H

#include <stddef.h>

enum { GF_REGULAR = 0, GF_SEMIBOLD, GF_MONO, GF_FILES };

/* The TrueType file `which` (GF_*): its bytes, or NULL. */
const unsigned char *gf_ttf(int which, size_t *len);

#endif
