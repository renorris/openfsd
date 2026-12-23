/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The client adapters the openfsd client can install, update, remove and
 * start (docs/adapters.md, docs/client.md "Programs and adapters"). Each is
 * published with the client in every release, as a zip of stored files
 * named in the platform's signed manifest (update.h). Installed, it lives
 * beside the client:
 *
 *   <client's directory>/adapters/<id>/<version>/   the adapter's files
 *   <client's directory>/adapters/<id>/current      the version in use
 *   <client's directory>/adapters/<id>/previous     the one before (removed
 *                                                   when nothing holds it)
 *
 * Pure: a table and names.
 */
#ifndef OPENFSD_GUI_ADAPTERS_H
#define OPENFSD_GUI_ADAPTERS_H

#include <stddef.h>

typedef struct {
    const char *id;       /* the manifest's adapter id */
    const char *title;    /* for people */
    const char *about;    /* one line */
    const char *platform; /* the one platform it runs on */
    const char *program;  /* what starts it, in its directory */
} gad_info;

size_t gad_count(void);
const gad_info *gad_at(size_t i);
const gad_info *gad_find(const char *id);
/* The adapter's file in a release (openfsd-adapter-ID-PLATFORM.zip). 0, or -1 if it does not fit. */
int gad_file_name(const gad_info *a, char *out, size_t cap);

#endif
