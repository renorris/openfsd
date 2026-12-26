/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Texts for people (core/text.h) appended to a buffer. */
#ifndef OPENFSD_CORE_TEXTBUF_H
#define OPENFSD_CORE_TEXTBUF_H

#include "core/buf.h"
#include "core/text.h"

/* A text with its placeholders filled in: buf_textf(&b, T(key), name, count). One without placeholders is no
 * format: buf_puts. */
void buf_textf(buf *b, const char *fmt, ...) TEXT_PRINTF(2, 3);

#endif
