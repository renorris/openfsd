/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* File names for the file dialog: see filelist.h. */
#include "gui/filelist.h"

#include <stdlib.h>
#include <string.h>

static unsigned char low(char c) { return (unsigned char)(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); }

void fl_free(fl_list *l)
{
    free(l->v);
    memset(l, 0, sizeof *l);
}

int fl_add(fl_list *l, const char *name, int dir, uint64_t size, int64_t mtime)
{
    size_t n = strlen(name);
    fl_entry *e;
    if (n == 0 || n >= FL_NAME || l->n >= FL_MAX)
        return -1;
    if (l->n == l->cap) {
        size_t cap = l->cap ? 2u * l->cap : 64u;
        e = realloc(l->v, cap * sizeof *e);
        if (e == NULL)
            return -1;
        l->v = e;
        l->cap = cap;
    }
    e = &l->v[l->n++];
    memcpy(e->name, name, n + 1u);
    e->dir = dir;
    e->size = size;
    e->mtime = mtime;
    return 0;
}

static int is_digit(char c) { return c >= '0' && c <= '9'; }

static int by_name(const void *pa, const void *pb)
{
    const fl_entry *x = pa, *y = pb;
    const char *a = x->name, *b = y->name;
    if (x->dir != y->dir)
        return x->dir ? -1 : 1;
    while (*a && *b) {
        if (is_digit(*a) && is_digit(*b)) {
            size_t i = 0, j = 0;
            while (*a == '0' && is_digit(a[1]))
                a++;
            while (*b == '0' && is_digit(b[1]))
                b++;
            while (is_digit(a[i]))
                i++;
            while (is_digit(b[j]))
                j++;
            if (i != j)
                return i < j ? -1 : 1;
            for (; i > 0; i--, a++, b++)
                if (*a != *b)
                    return *a < *b ? -1 : 1;
            continue;
        }
        if (low(*a) != low(*b))
            return low(*a) < low(*b) ? -1 : 1;
        a++;
        b++;
    }
    if (*a || *b)
        return *a ? 1 : -1;
    return strcmp(x->name, y->name);
}

static int by_time(const void *pa, const void *pb)
{
    const fl_entry *x = pa, *y = pb;
    if (x->dir != y->dir)
        return x->dir ? -1 : 1;
    if (x->mtime != y->mtime)
        return x->mtime > y->mtime ? -1 : 1;
    return by_name(pa, pb);
}

void fl_sort(fl_list *l, int by)
{
    if (l->n > 1u)
        qsort(l->v, l->n, sizeof *l->v, by == FL_BY_TIME ? by_time : by_name);
}

/* ---- extensions ---- */

size_t fl_ext(const char *name, const char *exts)
{
    size_t n = strlen(name);
    while (*exts) {
        size_t k = 0, i;
        while (*exts == ' ')
            exts++;
        while (exts[k] && exts[k] != ' ')
            k++;
        if (k > 0 && n > k) {
            for (i = 0; i < k && low(name[n - k + i]) == low(exts[i]); i++)
                ;
            if (i == k)
                return k;
        }
        exts += k;
    }
    return 0;
}

int fl_with_ext(const char *name, const char *exts, const char *ext, char *out, size_t cap)
{
    size_t n = strlen(name) - fl_ext(name, exts), e = strlen(ext);
    if (n + e + 1u > cap)
        return -1;
    memmove(out, name, n);
    memcpy(out + n, ext, e + 1u);
    return 0;
}

/* ---- paths ---- */

int fl_is_sep(char c, int windows) { return c == '/' || (windows && c == '\\'); }

/* What of a path is its root: "/", "C:\", "\\server\share\". */
static size_t root_len(const char *p, int windows)
{
    size_t n = 0;
    int parts;
    if (!windows)
        return p[0] == '/' ? 1u : 0u;
    if (((low(p[0]) >= 'a' && low(p[0]) <= 'z')) && p[1] == ':')
        return fl_is_sep(p[2], 1) ? 3u : 2u;
    if (!fl_is_sep(p[0], 1) || !fl_is_sep(p[1], 1))
        return 0;
    n = 2;
    for (parts = 0; parts < 2 && p[n]; parts++) {
        while (p[n] && !fl_is_sep(p[n], 1))
            n++;
        if (p[n])
            n++;
    }
    return n;
}

int fl_absolute(const char *path, int windows) { return root_len(path, windows) > 0; }

int fl_join(const char *dir, const char *name, int windows, char *out, size_t cap)
{
    char sep = windows ? '\\' : '/', t[2 * FL_PATH];
    size_t n = 0, root, i;
    if (!fl_absolute(name, windows)) {
        n = strlen(dir);
        if (n + 2u > sizeof t)
            return -1;
        memcpy(t, dir, n);
        if (n > 0 && !fl_is_sep(t[n - 1u], windows))
            t[n++] = sep;
    }
    if (n + strlen(name) + 1u > sizeof t)
        return -1;
    memcpy(t + n, name, strlen(name) + 1u);
    root = root_len(t, windows);
    if (root + 1u > cap)
        return -1;
    memcpy(out, t, root);
    if (windows)
        for (i = 0; i < root; i++)
            if (out[i] == '/')
                out[i] = '\\';
    if (windows && root == 2u && out[1] == ':' && cap > 3u)
        out[2] = '\\', n = 3; /* "C:" is not its root directory to Windows */
    else
        n = root;
    for (i = root; t[i];) { /* one part after another */
        size_t k = 0;
        while (fl_is_sep(t[i], windows))
            i++;
        while (t[i + k] && !fl_is_sep(t[i + k], windows))
            k++;
        if (k == 2u && t[i] == '.' && t[i + 1u] == '.') {
            while (n > root && !fl_is_sep(out[n - 1u], windows))
                n--;
            while (n > root && fl_is_sep(out[n - 1u], windows))
                n--;
        } else if (k > 0 && !(k == 1u && t[i] == '.')) {
            if (n + k + 2u > cap)
                return -1;
            if (n > 0 && !fl_is_sep(out[n - 1u], windows))
                out[n++] = sep;
            memcpy(out + n, t + i, k);
            n += k;
        }
        i += k;
    }
    out[n] = '\0';
    return 0;
}

int fl_parent(const char *path, int windows, char *out, size_t cap)
{
    size_t n = strlen(path), root = root_len(path, windows);
    while (n > root && fl_is_sep(path[n - 1u], windows))
        n--;
    if (n <= root)
        return -1;
    while (n > root && !fl_is_sep(path[n - 1u], windows))
        n--;
    while (n > root && fl_is_sep(path[n - 1u], windows))
        n--;
    if (n == 0 || n + 1u > cap)
        return -1;
    memmove(out, path, n);
    out[n] = '\0';
    return 0;
}

const char *fl_leaf(const char *path, int windows)
{
    const char *l = path;
    for (; *path; path++)
        if (fl_is_sep(*path, windows) && path[1])
            l = path + 1;
    return l;
}

int fl_name_ok(const char *name)
{
    static const char *const reserved[] = {"con", "prn", "aux", "nul"};
    size_t n = strlen(name), i, k;
    if (n == 0 || n >= FL_NAME || name[n - 1u] == ' ' || name[n - 1u] == '.' || name[0] == ' ')
        return 0;
    for (i = 0; i < n; i++)
        if ((unsigned char)name[i] < 0x20u || strchr("<>:\"/\\|?*", name[i]) != NULL)
            return 0;
    for (k = 0; k < sizeof reserved / sizeof reserved[0]; k++) {
        for (i = 0; i < 3u && low(name[i]) == (unsigned char)reserved[k][i]; i++)
            ;
        if (i == 3u && (name[3] == '\0' || name[3] == '.'))
            return 0;
    }
    return 1;
}

size_t fl_dir_part(const char *text, int windows)
{
    size_t i, n = 0;
    for (i = 0; text[i]; i++)
        if (fl_is_sep(text[i], windows))
            n = i + 1u;
    return n;
}

int fl_has(const char *name, const char *typed)
{
    size_t i, k;
    if (typed[0] == '\0')
        return 1;
    for (i = 0; name[i]; i++) {
        for (k = 0; typed[k] && low(name[i + k]) == low(typed[k]); k++)
            ;
        if (typed[k] == '\0')
            return 1;
    }
    return 0;
}

int fl_fit(const char *name, const char *typed, const char *exts)
{
    size_t n = strlen(typed), len = strlen(name), i;
    if (n > len)
        return 0;
    for (i = 0; i < n; i++)
        if (low(name[i]) != low(typed[i]))
            return 0;
    return n == len ? 3 : fl_ext(name, exts) == len - n ? 2 : 1;
}
