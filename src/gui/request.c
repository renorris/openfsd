/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Requests to the launcher from outside its window (request.h). */
#include "gui/request.h"

#include <string.h>

#include "core/slice.h"
#include "gui/adapters.h"
#include "gui/mapstat.h"

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

int greq_link(const char *text, char out[JOINLINK_MAX + 1])
{
    joinlink jl;
    out[0] = '\0';
    if (joinlink_parse(slice_cstr(text), &jl) != 0 ||
        joinlink_format(out, JOINLINK_MAX + 1, jl.host, jl.port, jl.pub) < 0) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

static int has_scheme(const char *z)
{
    static const char scheme[] = "openfsd:";
    size_t i;
    for (i = 0; i < sizeof scheme - 1u; i++)
        if (lower(z[i]) != scheme[i])
            return 0;
    return 1;
}

int greq_args(int argc, char *const *argv, char out[JOINLINK_MAX + 1])
{
    int i;
    out[0] = '\0';
    if (argc == 2 && has_scheme(argv[1]))
        return greq_link(argv[1], out) == 0 ? GREQ_ARGS_OK : GREQ_ARGS_BAD;
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--url") != 0)
            continue;
        if (i + 2 != argc)
            return GREQ_ARGS_REFUSED;
        return greq_link(argv[i + 1], out) == 0 ? GREQ_ARGS_OK : GREQ_ARGS_BAD;
    }
    return GREQ_ARGS_NONE;
}

static int put(char *out, size_t cap, size_t *at, const char *z)
{
    size_t n = strlen(z);
    if (*at + n + 1u > cap)
        return -1;
    memcpy(out + *at, z, n + 1u);
    *at += n;
    return 0;
}

int greq_window(const char *id)
{
    return strcmp(id, "map") == 0 ? GUI_WIN_MAP : strcmp(id, "sweatbox") == 0 ? GUI_WIN_SWEATBOX : -1;
}

int greq_format(const greq *r, char *out, size_t cap)
{
    size_t at = 0;
    const char *verb = r->kind == GREQ_SHOW ? "show" : r->kind == GREQ_JOIN ? "join " : r->kind == GREQ_LAUNCH ? "launch " : NULL;
    if (verb == NULL || put(out, cap, &at, verb) != 0)
        return -1;
    if (r->kind == GREQ_JOIN && put(out, cap, &at, r->link) != 0)
        return -1;
    if (r->kind == GREQ_LAUNCH && put(out, cap, &at, r->id) != 0)
        return -1;
    return put(out, cap, &at, "\n") == 0 ? (int)at : -1;
}

int greq_parse(greq *r, const char *text, size_t n)
{
    char z[GREQ_MAX + 1];
    memset(r, 0, sizeof *r);
    while (n > 0 && (text[n - 1u] == '\n' || text[n - 1u] == '\r'))
        n--;
    if (n == 0 || n > GREQ_MAX || memchr(text, '\0', n) != NULL)
        return -1;
    memcpy(z, text, n);
    z[n] = '\0';
    if (strcmp(z, "show") == 0) {
        r->kind = GREQ_SHOW;
    } else if (strncmp(z, "join ", 5) == 0) {
        r->kind = GREQ_JOIN;
        (void)greq_link(z + 5, r->link); /* "": shown as a link that does not work */
    } else if (strncmp(z, "launch ", 7) == 0 && (gad_find(z + 7) != NULL || greq_window(z + 7) >= 0)) {
        r->kind = GREQ_LAUNCH;
        memcpy(r->id, z + 7, strlen(z + 7) + 1u);
    } else {
        return -1;
    }
    return 0;
}

static int same_host(const char *a, const char *b)
{
    while (*a && lower(*a) == lower(*b)) {
        a++;
        b++;
    }
    return *a == *b;
}

int greq_match(const gset *s, const char *link, int *index)
{
    joinlink want, have;
    size_t i;
    int moved = -1;
    *index = -1;
    if (joinlink_parse(slice_cstr(link), &want) != 0)
        return GREQ_NET_NEW;
    for (i = 0; i < s->nnet; i++) {
        if (joinlink_parse(slice_cstr(s->net[i].link), &have) != 0 || memcmp(have.pub, want.pub, 32) != 0)
            continue;
        if (have.port == want.port && same_host(have.host, want.host)) {
            *index = (int)i;
            return GREQ_NET_SAVED;
        }
        if (moved < 0)
            moved = (int)i;
    }
    if (moved < 0)
        return GREQ_NET_NEW;
    *index = moved;
    return GREQ_NET_MOVED;
}

static int put_n(char *out, size_t cap, size_t *at, char c, size_t n)
{
    if (cap < n + 1u || *at > cap - n - 1u)
        return -1;
    memset(out + *at, c, n);
    *at += n;
    out[*at] = '\0';
    return 0;
}

int greq_quote(char *out, size_t cap, size_t *at, const char *arg)
{
    int quote = arg[0] == '\0' || strpbrk(arg, " \t\"") != NULL;
    size_t bs = 0; /* backslashes seen just before: they count double before a quote */
    if ((*at > 0 && put_n(out, cap, at, ' ', 1) != 0) || (quote && put_n(out, cap, at, '"', 1) != 0))
        return -1;
    for (; *arg; arg++) {
        if (*arg == '\\') {
            bs++;
            continue;
        }
        if (put_n(out, cap, at, '\\', *arg == '"' ? 2u * bs + 1u : bs) != 0 || put_n(out, cap, at, *arg, 1) != 0)
            return -1;
        bs = 0;
    }
    if (put_n(out, cap, at, '\\', quote ? 2u * bs : bs) != 0)
        return -1;
    return quote ? put_n(out, cap, at, '"', 1) : 0;
}
