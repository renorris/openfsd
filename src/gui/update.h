/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The client's updates, the pure half: which release to move to, and what
 * its signed manifest says. No I/O, clock or threads (updater.c runs the
 * checks and downloads; platform.c installs).
 *
 * A release that carries a client for a platform also carries two files
 * for it (each platform's build publishes its own, so one that is late or
 * missing holds back no other):
 *
 *   openfsd-client-PLATFORM.manifest      what to download, one line each:
 *       openfsd-client-manifest 1
 *       version v2.1.0
 *       asset PLATFORM <file name> <sha256 hex> <size>
 *       adapter ID PLATFORM <file name> <sha256 hex> <size>   (any number)
 *   openfsd-client-PLATFORM.manifest.sig  Ed25519 signature of the manifest's
 *                                         exact bytes, base64
 *                                         (tools/release-sign.c)
 *
 * PLATFORM is macos (universal), windows-x86_64, linux-x86_64 or
 * linux-aarch64. Adapter lines are from before the adapter channel below:
 * releases no longer have them, and the reader still takes them. Readers
 * skip lines they do not know, so later releases may add kinds of line.
 *
 * Client adapters (adapters.h) have a channel of their own, because their
 * clients change on their own schedule: one release on GitHub under the
 * fixed tag GUP_ADAPTERS_TAG (not a version, so clients from before the
 * channel and servers pass over it), with the adapters' zips and one signed
 * list of the newest of each:
 *
 *   openfsd-adapters.manifest
 *       openfsd-adapters-manifest 1
 *       serial 7                       one more with every publication; a
 *                                      client never goes back to a lower one
 *       adapter ID PLATFORM VERSION <file name> <sha256 hex> <size>
 *       supports ID PLATFORM <version of the client>...   (for people)
 *       builds ID PLATFORM <version>=<what its program file says>...
 *                                      for a client whose program file does
 *                                      not say the version its users know:
 *                                      the file's version, or "#" and its
 *                                      size in bytes when it has none
 *       needs ID PLATFORM <version>    the lowest openfsd client for it
 *   openfsd-adapters.manifest.sig      as above, by the same key
 *
 * The first line keeps the two kinds of manifest apart: neither passes for
 * the other, though one key signs both. A client installs the version
 * listed, higher or lower than what it has, so a bad one can be taken back
 * by listing the one before it under a higher serial.
 *
 * The client trusts a manifest only under the release key compiled into it
 * (update_key.h), and a download only if its SHA-256 and size match. The
 * channel picks the releases a client takes, as for servers (docs/install.md):
 * stable (releases), beta (also release candidates), dev (also development
 * builds).
 */
#ifndef OPENFSD_GUI_UPDATE_H
#define OPENFSD_GUI_UPDATE_H

#include <stddef.h>
#include <stdint.h>

#include "core/slice.h"

#define GUP_VERSION_MAX 64u
#define GUP_NAME_MAX 96u
#define GUP_MANIFEST_MAX 4096u
#define GUP_PLATFORM_MAX 32u

/* The manifest's and signature's file names for a platform. 0, or -1 if
 * the platform name does not fit or holds anything but [a-z0-9_-]. */
int gup_manifest_names(const char *platform, char name[GUP_NAME_MAX], char sig[GUP_NAME_MAX]);

enum { GUP_STABLE = 0, GUP_BETA, GUP_DEV };

/* A version: v?X.Y.Z with an optional pre-release (-rc.1, -dev.42,
 * -rc.1.dev.43: letters, digits and dots). Anything else (a checkout's git
 * describe, "dev") is not a version. */
int gup_is_version(const char *v);
/* Semver order: -1, 0, 1. Not-a-version sorts below every version. */
int gup_ver_cmp(const char *a, const char *b);
/* A development build (its pre-release ends in dev.N). */
int gup_is_dev(const char *v);
/* "stable", "beta", "dev" <-> GUP_*; -1 for anything else. */
int gup_channel_parse(const char *z);
const char *gup_channel_name(int ch);
/* Whether a release on GitHub with this tag and pre-release flag is on ch. */
int gup_on_channel(int ch, const char *tag, int prerelease);

/* GitHub's release list (GET /repos/O/R/releases): the highest version on
 * ch above `current` that carries platform's manifest and signature and is
 * not `skip` (may be NULL or ""). 1 and tag_out set, 0 when there is none,
 * -1 if the text is not a release list. */
int gup_pick(slice releases_json, int ch, const char *current, const char *skip, const char *platform,
             char tag_out[GUP_VERSION_MAX]);

#define GUP_ADAPTERS 8u
#define GUP_ADAPTER_ID_MAX 16u

/* a file of the release: its name, SHA-256 and size */
typedef struct {
    char name[GUP_NAME_MAX];
    uint8_t sha256[32];
    uint64_t size;
} gup_file;

typedef struct {
    char id[GUP_ADAPTER_ID_MAX]; /* [a-z0-9-] */
    gup_file file;
} gup_adapter;

typedef struct {
    char version[GUP_VERSION_MAX];
    char name[GUP_NAME_MAX];  /* this platform's file in the release */
    uint8_t sha256[32];
    uint64_t size;
    gup_adapter adapters[GUP_ADAPTERS]; /* this platform's adapters */
    size_t nadapters;
} gup_manifest;

/* The manifest's adapter `id`, or NULL. */
const gup_adapter *gup_manifest_adapter(const gup_manifest *m, const char *id);
/* An adapter id: 1 to 15 of [a-z0-9-]. */
int gup_adapter_id_ok(const char *id);

/* Check `sig_b64` over `text` under `pub`, then read the version and the
 * asset for `platform`. 0, or -1 with why[] set (a bad signature, no asset
 * for this platform, a malformed line). */
int gup_manifest_read(slice text, slice sig_b64, const uint8_t pub[32], const char *platform, gup_manifest *out,
                      char *why, size_t why_cap);

/* ---- the adapter channel ---- */

#define GUP_ADAPTERS_TAG "adapters"
#define GUP_ADAPTERS_NAME "openfsd-adapters.manifest"
#define GUP_ADAPTERS_SIG "openfsd-adapters.manifest.sig"
#define GUP_LIST_MAX 16384u
#define GUP_LISTED 16u
#define GUP_SUPPORTS_MAX 128u
#define GUP_BUILDS_MAX 256u

typedef struct {
    char id[GUP_ADAPTER_ID_MAX];
    char version[GUP_VERSION_MAX];
    gup_file file;
    char supports[GUP_SUPPORTS_MAX]; /* the client's versions it works with, space separated; "" not said */
    char builds[GUP_BUILDS_MAX];     /* "VERSION=WHAT ..." (gad_version_shown); "" none */
    char needs[GUP_VERSION_MAX];     /* the lowest openfsd client; "" any */
} gup_listed;

typedef struct {
    uint64_t serial;
    gup_listed ad[GUP_LISTED]; /* this platform's */
    size_t n;
} gup_list;

/* As gup_manifest_read, for the adapter list. A platform with no adapters
 * is fine (n is 0). */
int gup_list_read(slice text, slice sig_b64, const uint8_t pub[32], const char *platform, gup_list *out, char *why,
                  size_t why_cap);
/* The list's adapter `id`, or NULL. */
const gup_listed *gup_list_find(const gup_list *l, const char *id);

#endif
