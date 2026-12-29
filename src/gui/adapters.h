/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The pilot and controller clients the openfsd client starts on a network
 * (docs/adapters.md, docs/client.md "Your clients"): what each is called,
 * its adapter's program, and where it is usually installed. Which of them
 * have an adapter, and for which computers, is not here: the signed list of
 * the release's adapters says that (update.h, adchan.h).
 *
 * Looking for a client uses the places its installer puts it, and nothing
 * else about it: Windows' list of installed programs, the directory its
 * installer records, and the usual directories. gad_detect asks a gad_probe
 * for those, so it is pure (platform.c has the real one). Everything here is
 * a table and names: no I/O.
 */
#ifndef OPENFSD_GUI_ADAPTERS_H
#define OPENFSD_GUI_ADAPTERS_H

#include <stddef.h>

#include "core/text.h"

#define GAD_DIR_MAX 512u
#define GAD_COUNT 6

enum { GAD_PILOT = 0, GAD_ATC = 1 };
/* The kinds of computer an adapter's client is looked for on. */
enum { GAD_WINDOWS = 0, GAD_MACOS, GAD_LINUX };

typedef struct {
    const char *id;    /* the adapter's id: vpilot, xpilot, swift, euroscope, vatsys, vrc */
    const char *name;  /* the client's, for people */
    text_ref about;    /* one line */
    int kind;          /* GAD_PILOT, GAD_ATC */
    const char *program; /* the adapter's program without .exe */
    int other_version;   /* its program file has another version than the one its users know */
    int tells_updates;   /* an adapter of it that does not say so (clistat.h, updates_told): what it says about an
                            unsupported client ends with how support for it comes */
    /* Windows. The client's program below its directory, each place it may
     * be; `key`\`value`: where its installer records the directory (HKCU,
     * then HKLM); `listed`: how its name begins in the list of installed
     * programs. */
    const char *exe[3];
    const char *key, *value;
    const char *listed;
    /* Directories to look in, "%NAME%" at the start standing for the
     * environment's NAME ("~" for the home directory). */
    const char *win_dir[4];
    /* Elsewhere: the application itself (a bundle or a program). */
    const char *mac_app[3];
    const char *linux_app[3];
} gad_info;

size_t gad_count(void); /* GAD_COUNT */
const gad_info *gad_at(size_t i);
const gad_info *gad_find(const char *id);
int gad_index(const char *id); /* or -1 */
/* The adapter's program on a platform (update.h's names): openfsd-vrc.exe.
 * 0, or -1 if it does not fit. */
int gad_program(const gad_info *a, const char *platform, char *out, size_t cap);

/* What gad_detect asks. Each returns 0 and fills out, or -1. */
typedef struct {
    void *ud;
    int os; /* GAD_WINDOWS, ... */
    int (*env)(void *ud, const char *name, char *out, size_t cap);
    int (*exists)(void *ud, const char *path); /* 1 or 0 */
    /* a string in the registry, HKCU then HKLM */
    int (*reg)(void *ud, const char *key, const char *value, char *out, size_t cap);
    /* the i-th installed program whose name begins with `listed` (any
     * case): its directory; -1 after the last */
    int (*installed)(void *ud, const char *listed, int i, char *dir, size_t cap);
    /* a program file's version ("3.12.1"), or "#" and its size in bytes when it has none; an application's on macOS */
    int (*version)(void *ud, const char *path, char *out, size_t cap);
} gad_probe;

typedef struct {
    int found;
    char dir[GAD_DIR_MAX]; /* the client's install directory (elsewhere: the application) */
    char version[32];      /* as gad_probe says it (gad_version_shown); "" unknown */
} gad_found;

/* Look for a client: first in `chosen` (a directory the user gave; NULL or
 * "" for none), then in the usual places. */
void gad_detect(const gad_info *a, const gad_probe *p, const char *chosen, gad_found *out);
/* What a user pasted as a client's directory, into the form gad_detect
 * takes: quotes and spaces around it, a trailing separator, and the client's
 * own program (or its bin directory) at the end go. 0, or -1 when it is
 * empty, too long, not a full path, or has control characters. */
int gad_dir_clean(const gad_info *a, const char *text, char out[GAD_DIR_MAX]);

/* The version people know a client by, from what its program file says
 * (gad_found.version) and the adapter list's builds ("1.3.0=#5300000
 * 1.4.1=0.9.1"; "" while there is no list). 0, or -1 with out "" when it is
 * not known: a file without a version that is not listed, or one whose
 * version means nothing to people (other_version). */
int gad_version_shown(const gad_info *a, const char *file, const char *builds, char *out, size_t cap);
/* Whether `version` is one of the space-separated versions in `list`,
 * trailing ".0" parts ignored (3.2.14.0 is 3.2.14). An empty version or list
 * says nothing: 1. */
int gad_version_listed(const char *version, const char *list);

#endif
