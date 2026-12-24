/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Downloads and files for the client's updates (updater.c) and its adapters
 * (adchan.c): curl as a child process, and a file against the SHA-256 and
 * size a signed manifest gives it. */
#ifndef OPENFSD_GUI_FETCH_H
#define OPENFSD_GUI_FETCH_H

#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"
#include "gui/platform.h"

#ifndef OPENFSD_UPDATE_REPO
#define OPENFSD_UPDATE_REPO "renorris/openfsd"
#endif

#define GFT_PATH 1024u
#define GFT_DOWNLOAD_MAX ((uint64_t)512 << 20)

/* Where releases come from: GitHub, or (tests) the server and key in
 * OPENFSD_CLIENT_UPDATE_URL and OPENFSD_CLIENT_UPDATE_KEY. */
typedef struct {
    char base[256]; /* "" for GitHub; else http(s)://host:port serving /releases and /download/TAG/NAME */
    uint8_t key[32];
} gft_source;

int gft_source_get(gft_source *s); /* 0, or -1: a test server without its key */
/* The address of a release's file. */
void gft_url(const gft_source *s, const char *tag, const char *name, char *out, size_t cap);
/* a, b and c in a row. 0, or -1 if it does not fit. */
int gft_join(char *out, size_t cap, const char *a, const char *b, const char *c);
/* curl -fsSL ... -o file url [-o file url]: the pairs end at NULL. What it
 * says goes into err_path. NULL if it could not start. */
plat_proc *gft_curl(const gft_source *s, long max_time, const char *err_path, const char *const *pairs);
/* The first line curl wrote to err_path ("" if none). */
void gft_curl_error(const char *err_path, char *out, size_t cap);
/* A whole file, at most max bytes. 0 or -1. */
int gft_read(const char *path, size_t max, buf *out);
/* The file has this size and SHA-256. */
int gft_matches(const char *path, const uint8_t sha[32], uint64_t size);
/* How much of `want` bytes is there, 0..100, or -1. */
int gft_percent(const char *path, uint64_t want);

#endif
