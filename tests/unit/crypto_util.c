/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "crypto_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int nibble(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

size_t t_unhex(const char *hex, uint8_t *out, size_t cap)
{
    size_t n = strlen(hex), i;
    if (strcmp(hex, "-") == 0)
        return 0;
    if (n % 2 != 0 || n / 2 > cap)
        return (size_t)-1;
    for (i = 0; i < n / 2; i++) {
        int hi = nibble(hex[2 * i]), lo = nibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0)
            return (size_t)-1;
        out[i] = (uint8_t)(hi << 4 | lo);
    }
    return n / 2;
}

void t_hex(const uint8_t *in, size_t n, char *out)
{
    static const char D[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < n; i++) {
        out[2 * i] = D[in[i] >> 4];
        out[2 * i + 1] = D[in[i] & 15];
    }
    out[2 * n] = '\0';
}

char *t_read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    char *p = NULL;
    long len;
    if (f == NULL)
        return NULL;
    if (fseek(f, 0, SEEK_END) == 0 && (len = ftell(f)) >= 0 && fseek(f, 0, SEEK_SET) == 0 &&
        (p = malloc((size_t)len + 1)) != NULL) {
        if (fread(p, 1, (size_t)len, f) != (size_t)len) {
            free(p);
            p = NULL;
        } else {
            p[len] = '\0';
            if (n)
                *n = (size_t)len;
        }
    }
    fclose(f);
    return p;
}

int t_next_record(char **cursor, char **f, int max)
{
    for (;;) {
        char *line = *cursor, *end, *s;
        int k = 0;
        if (line == NULL || *line == '\0')
            return -1;
        end = strchr(line, '\n');
        if (end) {
            *end = '\0';
            *cursor = end + 1;
        } else {
            *cursor = line + strlen(line);
        }
        if (end && end > line && end[-1] == '\r')
            end[-1] = '\0';
        if (line[0] == '#' || line[0] == '\0')
            continue;
        s = line;
        while (*s && k < max) {
            while (*s == ' ')
                *s++ = '\0';
            if (*s == '\0')
                break;
            f[k++] = s;
            while (*s && *s != ' ')
                s++;
        }
        return k;
    }
}
