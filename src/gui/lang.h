/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The language of this program, the first of these that it has texts for:
 *
 *   1. the one the user chose in it (client.conf, "language"),
 *   2. the one of their account, as a server said it last ("language-account"),
 *   3. the computer's,
 *   4. English.
 *
 * Every process of the client works it out for itself: the launcher, and each
 * window it opens. The adapters get only what the user chose, and do the rest
 * themselves (adapter/adapter.h). No I/O; one thread, the window's. */
#ifndef OPENFSD_GUI_LANG_H
#define OPENFSD_GUI_LANG_H

#include "core/text.h"

/* At the start: the computer's language, a tag or "" (plat_language). */
void glang_init(const char *computer);
/* From the settings, tags or "". */
void glang_set(const char *chosen, const char *account);
/* A server said the account's, "" none. */
void glang_account(const char *tag);
/* What a server is told (v2c_config.language): the user's choice (*chosen 1),
 * or the computer's language. "" when that is not known. */
const char *glang_tag(int *chosen);
/* What it is without a choice. */
text_lang glang_automatic(void);

#endif
