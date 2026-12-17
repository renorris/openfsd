/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The built-in facility set the nas engine serves when no data directory
 * is configured: a small synthetic ARTCC around Dublin (EISN, with the
 * DUB terminal facility and the EIDW tower), its two video maps and a nav
 * data file holding the airport and one fix. The geometry is idealised
 * (an east-west runway at the EIDW reference point), not survey data.
 */
#ifndef OPENFSD_ATC_DEMO_H
#define OPENFSD_ATC_DEMO_H

#include <stddef.h>

#include "core/buf.h"

#define NAS_DEMO_ARTCC "EISN"

/* The ARTCC document. */
void nas_demo_artcc(buf *out);
/* A video map by id: 0, or -1 if there is none. */
int nas_demo_video_map(const char *id, buf *out);
/* The nav data file (protobuf: airports and fixes). */
void nas_demo_navdata(buf *out);
/* The alias file. */
const char *nas_demo_aliases(void);

#endif
