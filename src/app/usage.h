/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* `openfsd --help` and the help of the commands: the words are in locale/
 * ([server.help]), one text for each option; the flags, what is given with
 * them and the columns are here. In this program's own language. */
#ifndef OPENFSD_APP_USAGE_H
#define OPENFSD_APP_USAGE_H

#include "core/buf.h"

/* All of it. */
void usage_put(buf *out);
/* The part about clusters, which `openfsd cluster --help` prints alone. */
void usage_cluster(buf *out);

#endif
