/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The client adapters (adapters.h). */
#include "gui/adapters.h"

#include <stdio.h>
#include <string.h>

static const gad_info known[] = {
    {"vpilot", "vPilot adapter", "Fly vPilot 3.12.1 on this network, with no openfsd link to run", "windows-x86_64",
     "OpenfsdVpilot.exe"},
};

size_t gad_count(void) { return sizeof known / sizeof known[0]; }

const gad_info *gad_at(size_t i) { return i < gad_count() ? &known[i] : NULL; }

const gad_info *gad_find(const char *id)
{
    size_t i;
    for (i = 0; id != NULL && i < gad_count(); i++)
        if (strcmp(known[i].id, id) == 0)
            return &known[i];
    return NULL;
}

int gad_file_name(const gad_info *a, char *out, size_t cap)
{
    int n = snprintf(out, cap, "openfsd-adapter-%s-%s.zip", a->id, a->platform);
    return n < 0 || (size_t)n >= cap ? -1 : 0;
}
