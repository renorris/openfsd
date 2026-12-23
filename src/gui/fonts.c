/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The fonts in third_party/fonts, compiled in (fonts.h). */
#include "gui/fonts.h"

#include "gui_fonts.h" /* generated: $(BUILD)/gen/gui_fonts.h */

const unsigned char *gf_ttf(int which, size_t *len)
{
    switch (which) {
    case GF_REGULAR:
        *len = FONT_REGULAR_LEN;
        return FONT_REGULAR_DATA;
    case GF_SEMIBOLD:
        *len = FONT_SEMIBOLD_LEN;
        return FONT_SEMIBOLD_DATA;
    case GF_MONO:
        *len = FONT_MONO_LEN;
        return FONT_MONO_DATA;
    default:
        *len = 0;
        return NULL;
    }
}
