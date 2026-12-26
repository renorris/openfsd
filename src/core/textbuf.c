/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "core/textbuf.h"

#include <stdarg.h>

void buf_textf(buf *b, const char *fmt, ...)
{
    char small[512];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = text_vsnprintf(small, sizeof small, fmt, ap);
    va_end(ap);
    if (n < 0) {
        b->err = 1;
    } else if ((size_t)n < sizeof small) {
        buf_put(b, small, (size_t)n);
    } else if (buf_reserve(b, (size_t)n + 1u) == 0) {
        va_start(ap, fmt);
        (void)text_vsnprintf(b->p + b->len, (size_t)n + 1u, fmt, ap);
        va_end(ap);
        b->len += (size_t)n;
    }
}
