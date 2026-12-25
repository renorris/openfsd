/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What all kinds of process of openfsd-client share (app.h). */
#include "gui/app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int app_default_dir(char *out, size_t cap)
{
#ifdef _WIN32
    const char *base = getenv("APPDATA");
    const char *leaf = "\\openfsd-client";
#else
    const char *base = getenv("HOME");
    const char *leaf = "/.openfsd-client";
#endif
    size_t bn, ln = strlen(leaf);
    if (base == NULL || base[0] == '\0')
        return -1;
    bn = strlen(base);
    if (bn + ln + 1u > cap)
        return -1;
    memcpy(out, base, bn);
    memcpy(out + bn, leaf, ln + 1u);
    return 0;
}

void app_copy(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(src);
    if (cap == 0)
        return;
    if (n >= cap)
        n = cap - 1u;
    memmove(dst, src, n);
    dst[n] = '\0';
}

int app_write_file(const char *path, const buf *b)
{
    FILE *f = fopen(path, "wb");
    int rc = 0;
    if (f == NULL)
        return -1;
    if (fwrite(b->p, 1, b->len, f) != b->len)
        rc = -1;
    if (fclose(f) != 0)
        rc = -1;
    return rc;
}

const char *app_log_line(int quiet, const char *line)
{
    if (!quiet) {
        fputs(line, stderr);
        fputc('\n', stderr);
    }
    if (strlen(line) > 11u && line[10] == 'T')
        line += 11; /* keep the time of day, drop the date */
    return line;
}
