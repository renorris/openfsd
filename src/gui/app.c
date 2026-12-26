/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What all kinds of process of openfsd-client share (app.h). */
#include "gui/app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gui/lang.h"
#include "gui/platform.h"
#include "gui/settings.h"
#include "v2/msg.h"

void app_language(const char *dir)
{
    static gset disk; /* large: not on the stack */
    char tag[V2_LANGUAGE_MAX + 1u];
    if (dir == NULL) {
        glang_init(plat_language(tag, sizeof tag) == 0 ? tag : "");
        return;
    }
    gset_defaults(&disk);
    if (gset_load(&disk, dir) == 0)
        glang_set(disk.language, disk.account_language);
}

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

void app_complain(const char *fmt, ...)
{
    char text[2048];
    va_list ap;
    va_start(ap, fmt);
    (void)text_vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    fprintf(stderr, "openfsd-client: %s\n", text);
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
