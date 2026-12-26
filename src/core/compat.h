/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Compatibility levels: how servers of different releases run side by side
 * (docs/upgrades.md).
 *
 * A level names what servers may say to each other and keep in the store:
 * replicated operations, database schema, control-plane requests. A
 * release that adds any of those raises OPENFSD_COMPAT; one that does not
 * keeps it. Every server reports its level (cluster hello, edge
 * registration, /readyz). A network runs at one level, the lowest any of
 * its servers supports: a replicated group records it in its log and
 * raises it only when every member supports the next one and has run for a
 * while, so new kinds of writes and schema changes start only once no
 * server of the network would misread them, and a rolling update never has
 * to stop.
 *
 * OPENFSD_COMPAT_MIN is the lowest level this binary still runs at: it keeps
 * the code for every level from there up (reading the older schema,
 * holding back newer requests). A group at a lower level refuses it; so
 * that a rolling update stays possible, raise it only after a release that
 * served the older level beside the newer one.
 *
 * 1: the first v2 releases. 2: the language of an account.
 */
#ifndef OPENFSD_CORE_COMPAT_H
#define OPENFSD_CORE_COMPAT_H

#define OPENFSD_COMPAT 2
#define OPENFSD_COMPAT_MIN 1

#endif
