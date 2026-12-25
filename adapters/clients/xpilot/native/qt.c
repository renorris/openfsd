/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Strings and lists as the client's Qt lays them out. */
#include "xp.h"

#include <string.h>

qstr qs(const char *utf8)
{
    struct { int64_t n; const char *p; } view;
    qstr s;
    memset(&s, 0, sizeof s);
    view.p = utf8 ? utf8 : "";
    view.n = (int64_t)strlen(view.p);
    f_from_utf8(&s, &view);
    return s;
}
void qs_free(qstr *s)
{
    if (s->d != NULL && InterlockedDecrement((volatile LONG *)s->d) == 0)
        f_dealloc(s->d, 2, 8);
    memset(s, 0, sizeof *s);
}
char *qs_get(const qstr *s, char *out, size_t cap)
{
    int n = 0;
    int64_t len = s->n, max = (int64_t)(cap - 1) / 3;
    out[0] = 0;
    if (len > max) {
        len = max;
        if (len > 0 && s->p[len - 1] >= 0xd800 && s->p[len - 1] < 0xdc00)
            len--;
    }
    if (len > 0 && s->p != NULL)
        n = WideCharToMultiByte(CP_UTF8, 0, (const WCHAR *)s->p, (int)len, out, (int)cap - 1, NULL, NULL);
    out[n > 0 ? n : 0] = 0;
    return out;
}
const qstr *ql_at(const qlist *l, int64_t i)
{
    static const qstr none;
    return i < l->n ? (const qstr *)l->p + i : &none;
}
void ql_init(qlist *l, void *items, int64_t n)
{
    l->d = NULL;
    l->p = items;
    l->n = n;
}
double clock_s(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER t;
    if (f.QuadPart == 0)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
}
