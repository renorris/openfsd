/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The packed Natural Earth lines (third_party/naturalearth/geo.bin),
 * compiled in by tools/embed.c so the client needs no data files. */
#include "gui/geo.h"

#include "gui_geo.h" /* generated: $(BUILD)/gen/gui_geo.h */

const unsigned char *gg_embedded(size_t *len)
{
    *len = GEO_BIN_LEN;
    return GEO_BIN_DATA;
}
