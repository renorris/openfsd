/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "core/text.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

a32 text_lang_own_ = {TEXT_ENGLISH};

text_lang text_lang_ok(int l) { return l >= 0 && l < TEXT_LANGS ? l : TEXT_ENGLISH; }
void text_lang_set(text_lang l) { a32_store(&text_lang_own_, (uint32_t)text_lang_ok(l)); }

const char *text_get(text_lang l, text_ref r) { return r[l]; }

int text_form_one_other(long long n) { return n == 1 ? TEXT_ONE : TEXT_OTHER; }
int text_form_other(long long n)
{
    (void)n;
    return TEXT_OTHER;
}

const char *text_form_(const text_forms *forms, long long n, const char *one, const char *other, text_lang l)
{
    (void)one;
    (void)other;
    return forms[l].f[text_langs[l].form(n)];
}

/* ---- which language ---- */

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c; }

/* The length of the tag at s: up to its end, or what cannot be in one. */
static size_t tag_len(const char *s)
{
    size_t n = 0;
    while ((s[n] >= '0' && s[n] <= '9') || (lower(s[n]) >= 'a' && lower(s[n]) <= 'z') || s[n] == '-' || s[n] == '_')
        n++;
    return n;
}

/* Is the tag s[0..n) the first subtags of `of`, or all of it? 2: all of it. */
static int tag_starts(const char *s, size_t n, const char *of)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (of[i] == '\0' || lower(s[i] == '_' ? '-' : s[i]) != lower(of[i]))
            return 0;
    return of[n] == '\0' ? 2 : of[n] == '-';
}

static text_lang find(const char *tag, size_t n)
{
    int l;
    size_t whole = n;
    while (n > 0) {
        for (l = 0; l < TEXT_LANGS; l++)
            if (tag_starts(tag, n, text_langs[l].tag) == 2)
                return l;
        do
            n--;
        while (n > 0 && tag[n] != '-' && tag[n] != '_');
    }
    /* Not one of its parents: another region of the same language. */
    for (n = 0; n < whole && tag[n] != '-' && tag[n] != '_'; n++)
        ;
    for (l = 0; n > 0 && l < TEXT_LANGS; l++)
        if (tag_starts(tag, n, text_langs[l].tag))
            return l;
    return -1;
}

text_lang text_lang_find(const char *tag)
{
    size_t n = tag != NULL ? tag_len(tag) : 0;
    return n > 0 && n < 36u ? find(tag, n) : -1;
}

const char *text_env_tag(void)
{
    static const char *const NAMES[] = {"LC_ALL", "LC_MESSAGES", "LANG"};
    size_t i;
    for (i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++) {
        const char *v = getenv(NAMES[i]);
        if (v != NULL && v[0] != '\0')
            return (v[0] == 'C' && (v[1] == '\0' || v[1] == '.')) || strcmp(v, "POSIX") == 0 ? "en" : v;
    }
    return "";
}

text_lang text_lang_env(void) { return text_lang_ok(text_lang_find(text_env_tag())); }

/* q=0.8 as 800; 1000 without one. */
static int quality(const char *s, const char *end)
{
    int q, i, scale = 100;
    while (s < end && *s != ';')
        s++;
    for (i = 0; s < end && (*s == ';' || *s == ' ' || *s == '\t'); s++)
        i++;
    if (i == 0 || end - s < 3 || lower(s[0]) != 'q' || s[1] != '=')
        return 1000;
    q = s[2] == '1' ? 1000 : 0;
    if (q == 0 && end - s > 3 && s[3] == '.')
        for (s += 4; s < end && *s >= '0' && *s <= '9' && scale > 0; s++, scale /= 10)
            q += (*s - '0') * scale;
    return q;
}

text_lang text_lang_accept(const char *h)
{
    int best = -1, best_q = 0, seen = 0;
    while (h != NULL && *h != '\0' && seen++ < 32) {
        const char *end;
        size_t n;
        while (*h == ' ' || *h == '\t' || *h == ',')
            h++;
        end = h + strcspn(h, ",");
        n = tag_len(h);
        if (n > 0 && n < 36u) {
            int q = quality(h + n, end), l = q > best_q ? find(h, n) : -1;
            if (l >= 0) {
                best = l;
                best_q = q;
            }
        }
        h = end;
    }
    return best;
}

/* ---- formats with numbered arguments ---- */

/* What a conversion takes from the argument list. */
typedef enum { A_NONE, A_INT, A_UINT, A_LONG, A_ULONG, A_LLONG, A_ULLONG, A_DOUBLE, A_STR } arg_kind;
typedef union {
    long long i;
    unsigned long long u;
    double d;
    const char *s;
} arg;

#define ARGS 16

/* One conversion, "%2$-8.*1$s": [p, end) without the numbers is what printf gets. */
typedef struct {
    const char *end;
    char flags[12]; /* flags and width */
    int prec;       /* -1: none */
    int prec_arg;   /* the argument with the precision, from 1; 0: none */
    int longs;      /* l's */
    char conv;
    int at; /* the argument, from 1 */
} conversion;

static const char *number(const char *p, int *v)
{
    int n = 0;
    while (*p >= '0' && *p <= '9' && n < 10000)
        n = n * 10 + (*p++ - '0');
    *v = n;
    return p;
}

/* Parses the conversion at p (after the '%'). -1: not one of ours. */
static int conversion_at(const char *p, conversion *c)
{
    size_t n = 0;
    memset(c, 0, sizeof *c);
    c->prec = -1;
    p = number(p, &c->at);
    if (*p++ != '$' || c->at < 1 || c->at > ARGS)
        return -1;
    while (*p != '\0' && strchr("-+ #0123456789", *p) != NULL) {
        if (n + 1 >= sizeof c->flags)
            return -1;
        c->flags[n++] = *p++;
    }
    if (*p == '.') {
        p++;
        if (*p == '*') {
            p = number(p + 1, &c->prec_arg);
            if (*p++ != '$' || c->prec_arg < 1 || c->prec_arg > ARGS)
                return -1;
        } else {
            p = number(p, &c->prec);
        }
    }
    while (*p == 'l' && c->longs < 2) {
        c->longs++;
        p++;
    }
    if (*p == '\0' || strchr("dixXucsf", *p) == NULL)
        return -1;
    c->conv = *p;
    c->end = p + 1;
    return 0;
}

static arg_kind kind_of(const conversion *c)
{
    switch (c->conv) {
    case 's': return A_STR;
    case 'f': return A_DOUBLE;
    case 'c': return A_INT;
    case 'd':
    case 'i': return c->longs == 0 ? A_INT : c->longs == 1 ? A_LONG : A_LLONG;
    default: return c->longs == 0 ? A_UINT : c->longs == 1 ? A_ULONG : A_ULLONG;
    }
}

/* The formats below are put together from conversions that conversion_at has checked. */
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#endif

static int put_one(char *out, size_t cap, const conversion *c, const arg *a)
{
    char f[40];
    int prec = c->prec_arg > 0 ? (int)a[c->prec_arg - 1].i : c->prec;
    const arg *v = &a[c->at - 1];
    if (prec < 0 && c->conv != 'f')
        prec = c->conv == 's' ? 0x7fffffff : 1; /* printf's own */
    else if (prec < 0)
        prec = 6;
    switch (c->conv) {
    case 's': snprintf(f, sizeof f, "%%%s.*s", c->flags); return snprintf(out, cap, f, prec, v->s != NULL ? v->s : "(null)");
    case 'f': snprintf(f, sizeof f, "%%%s.*f", c->flags); return snprintf(out, cap, f, prec, v->d);
    case 'c': snprintf(f, sizeof f, "%%%sc", c->flags); return snprintf(out, cap, f, (int)v->i);
    case 'd':
    case 'i':
        /* ('0' as a flag counts only without a precision) */
        if (c->prec < 0 && c->prec_arg == 0) {
            snprintf(f, sizeof f, "%%%slld", c->flags);
            return snprintf(out, cap, f, v->i);
        }
        snprintf(f, sizeof f, "%%%s.*lld", c->flags);
        return snprintf(out, cap, f, prec, v->i);
    default:
        if (c->prec < 0 && c->prec_arg == 0) {
            snprintf(f, sizeof f, "%%%sll%c", c->flags, c->conv);
            return snprintf(out, cap, f, v->u);
        }
        snprintf(f, sizeof f, "%%%s.*ll%c", c->flags, c->conv);
        return snprintf(out, cap, f, prec, v->u);
    }
}

int text_vsnprintf(char *out, size_t cap, const char *fmt, va_list ap)
{
    arg_kind kind[ARGS] = {A_NONE};
    arg a[ARGS];
    const char *p;
    size_t len = 0;
    int i, n = 0;
    conversion c;
    /* As it is, unless its arguments are numbered: all are, or none. */
    for (p = strchr(fmt, '%'); p != NULL && p[1] == '%'; p = strchr(p + 2, '%'))
        ;
    if (p == NULL || conversion_at(p + 1, &c) != 0)
        return vsnprintf(out, cap, fmt, ap);
    for (p = fmt; (p = strchr(p, '%')) != NULL;) {
        if (p[1] == '%') {
            p += 2;
            continue;
        }
        if (conversion_at(p + 1, &c) != 0)
            return -1;
        kind[c.at - 1] = kind_of(&c);
        n = c.at > n ? c.at : n;
        if (c.prec_arg > 0) {
            kind[c.prec_arg - 1] = A_INT;
            n = c.prec_arg > n ? c.prec_arg : n;
        }
        p = c.end;
    }
    memset(a, 0, sizeof a);
    for (i = 0; i < n; i++)
        switch (kind[i]) {
        case A_INT: a[i].i = va_arg(ap, int); break;
        case A_UINT: a[i].u = va_arg(ap, unsigned); break;
        case A_LONG: a[i].i = va_arg(ap, long); break;
        case A_ULONG: a[i].u = va_arg(ap, unsigned long); break;
        case A_LLONG: a[i].i = va_arg(ap, long long); break;
        case A_ULLONG: a[i].u = va_arg(ap, unsigned long long); break;
        case A_DOUBLE: a[i].d = va_arg(ap, double); break;
        case A_STR: a[i].s = va_arg(ap, const char *); break;
        case A_NONE:
        default: return -1; /* a hole: nobody knows what to skip */
        }
    for (p = fmt; *p != '\0';) {
        size_t room = len < cap ? cap - len : 0;
        if (*p == '%' && p[1] != '%') {
            int w;
            if (conversion_at(p + 1, &c) != 0 || (w = put_one(room > 0 ? out + len : NULL, room, &c, a)) < 0)
                return -1;
            len += (size_t)w;
            p = c.end;
            continue;
        }
        if (*p == '%')
            p++;
        if (room > 1)
            out[len] = *p;
        len++;
        p++;
        if (cap > 0)
            out[len < cap ? len : cap - 1] = '\0';
    }
    return len > 0x7fffffffu ? -1 : (int)len;
}

int text_snprintf(char *out, size_t cap, const char *fmt, ...)
{
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = text_vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n;
}
