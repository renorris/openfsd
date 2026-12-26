/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What the sweatbox said, against the texts of locale/: a test names the text and
 * has none of its words. */
#ifndef OPENFSD_TEST_SBX_TEXT_H
#define OPENFSD_TEST_SBX_TEXT_H

#include <stdarg.h>
#include <string.h>

#include "core/text.h"
#include "sweatbox/apt.h"

/* Where in said the text fmt is, with any values at all in its placeholders; NULL: nowhere. */
static inline const char *text_like(const char *said, const char *fmt)
{
    const char *found = NULL;
    while (*fmt != '\0') {
        char part[512];
        size_t n = 0;
        const char *at;
        while (*fmt != '\0' && !(fmt[0] == '%' && fmt[1] != '%') && n + 1u < sizeof part) {
            fmt += fmt[0] == '%'; /* "%%" */
            part[n++] = *fmt++;
        }
        part[n] = '\0';
        at = strstr(said, part);
        if (at == NULL)
            return NULL;
        if (found == NULL)
            found = at;
        said = at + n;
        if (*fmt == '%') { /* the value: up to the letter that ends its format */
            fmt += 1u + strcspn(fmt + 1, "sdiuxXfc");
            fmt += *fmt != '\0';
        }
    }
    return found;
}

/* Is there an issue that says this, perhaps behind a place ("stand 101: ")? */
static inline int has_text(const sbx_issues *is, const char *fmt, ...) TEXT_PRINTF(2, 3);
static inline int has_text(const sbx_issues *is, const char *fmt, ...)
{
    char want[600];
    size_t i;
    va_list ap;
    va_start(ap, fmt);
    text_vsnprintf(want, sizeof want, fmt, ap);
    va_end(ap);
    for (i = 0; i < is->n; i++) {
        size_t n = strlen(is->v[i].text), k = strlen(want);
        if (n >= k && strcmp(is->v[i].text + n - k, want) == 0)
            return 1;
    }
    return 0;
}

/* The same, whatever the values are. */
static inline int has_like(const sbx_issues *is, const char *fmt)
{
    size_t i;
    for (i = 0; i < is->n; i++)
        if (text_like(is->v[i].text, fmt) != NULL)
            return 1;
    return 0;
}

#endif
