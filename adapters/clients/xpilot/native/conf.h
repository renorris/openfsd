/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The client's settings file for sessions of openfsd, made from the user's own. Pure: tests/conf_test.c. */
#ifndef XP_CONF_H
#define XP_CONF_H
#include <stddef.h>
#include <stdint.h>

#include "core/buf.h"

enum { CONF_MAX = 256 << 10 };
/* in: the file to take harmless settings from, or NULL for none. 1: taken over; 0: there was nothing to read, or it
 * is damaged, and out has the client's defaults. Either way out is complete, so the client asks no first-run questions.
 * The account, server and server list of `in` are never copied or decoded. */
int conf_make(const char *in, size_t n, uint32_t cid, const char *name, buf *out);
/* An object with only these settings of `in`, their values as they are written there. 1; 0: `in` is damaged. */
int conf_pick(const char *in, size_t n, const char *const *keep, size_t nkeep, buf *out);
#endif
