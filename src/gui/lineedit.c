/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* See lineedit.h. */
#include "gui/lineedit.h"

#include <stdlib.h>
#include <string.h>

#include "crypto/aead.h"

void le_init(le *e) { memset(e, 0, sizeof *e); }

void le_free(le *e)
{
    int i;
    for (i = 0; i < e->nhist; i++)
        free(e->hist[i]);
    crypto_wipe_mem(e, sizeof *e);
}

static int inside(char c) { return ((unsigned char)c & 0xC0u) == 0x80u; } /* a character goes on */

static size_t left_of(const le *e, size_t at)
{
    if (at > 0)
        at--;
    while (at > 0 && inside(e->line[at]))
        at--;
    return at;
}

static size_t right_of(const le *e, size_t at)
{
    if (at < e->n)
        at++;
    while (at < e->n && inside(e->line[at]))
        at++;
    return at;
}

static size_t word_left(const le *e)
{
    size_t at = e->cur;
    while (at > 0 && e->line[at - 1u] == ' ')
        at--;
    while (at > 0 && e->line[at - 1u] != ' ')
        at--;
    return at;
}

static size_t word_right(const le *e)
{
    size_t at = e->cur;
    while (at < e->n && e->line[at] == ' ')
        at++;
    while (at < e->n && e->line[at] != ' ')
        at++;
    return at;
}

/* Bytes from..to are taken out. */
static int cut(le *e, size_t from, size_t to)
{
    if (from >= to)
        return LE_NONE;
    memmove(e->line + from, e->line + to, e->n - to + 1u);
    e->n -= to - from;
    e->cur = from;
    return LE_CHANGED;
}

static int go(le *e, size_t at)
{
    if (at == e->cur)
        return LE_NONE;
    e->cur = at;
    return LE_CHANGED;
}

void le_set(le *e, const char *line, size_t cur)
{
    size_t n = strlen(line);
    n = n < LE_CAP ? n : LE_CAP - 1u;
    memmove(e->line, line, n);
    e->line[n] = '\0';
    e->n = n;
    e->cur = cur < n ? cur : n;
}

static int look_back(le *e, int by)
{
    int at = e->at + by;
    if (e->secret || at < 0 || at > e->nhist)
        return LE_NONE;
    if (e->at == e->nhist)
        memcpy(e->written, e->line, e->n + 1u);
    e->at = at;
    le_set(e, at == e->nhist ? e->written : e->hist[at], LE_CAP);
    return LE_CHANGED;
}

void le_next(le *e)
{
    char *z;
    if (!e->secret && e->n > 0 && (e->nhist == 0 || strcmp(e->hist[e->nhist - 1], e->line) != 0) &&
        (z = malloc(e->n + 1u)) != NULL) {
        memcpy(z, e->line, e->n + 1u);
        if (e->nhist == LE_HISTORY) {
            free(e->hist[0]);
            memmove(&e->hist[0], &e->hist[1], (LE_HISTORY - 1u) * sizeof e->hist[0]);
            e->nhist--;
        }
        e->hist[e->nhist++] = z;
    }
    crypto_wipe_mem(e->line, sizeof e->line);
    e->at = e->nhist;
    e->n = e->cur = 0;
}

/* The end of an escape sequence. */
static int sequence(le *e)
{
    const char *z = e->esc;
    char last = z[e->nesc - 1u];
    int by_word = strchr(z, ';') != NULL; /* with Ctrl or Alt */
    if (z[0] == 'b')
        return go(e, word_left(e));
    if (z[0] == 'f')
        return go(e, word_right(e));
    if (z[0] == 'd')
        return cut(e, e->cur, word_right(e));
    if (z[0] == 0x7f)
        return cut(e, word_left(e), e->cur);
    if (z[0] != '[' && z[0] != 'O')
        return LE_NONE;
    switch (last) {
    case 'A': return look_back(e, -1);
    case 'B': return look_back(e, 1);
    case 'C': return go(e, by_word ? word_right(e) : right_of(e, e->cur));
    case 'D': return go(e, by_word ? word_left(e) : left_of(e, e->cur));
    case 'H': return go(e, 0);
    case 'F': return go(e, e->n);
    case '~':
        if (strcmp(z, "[3~") == 0)
            return cut(e, e->cur, right_of(e, e->cur));
        if (strcmp(z, "[1~") == 0 || strcmp(z, "[7~") == 0)
            return go(e, 0);
        if (strcmp(z, "[4~") == 0 || strcmp(z, "[8~") == 0)
            return go(e, e->n);
        return LE_NONE;
    default: return LE_NONE;
    }
}

int le_key(le *e, unsigned char c)
{
    if (e->nesc > 0) { /* esc[0] stands for the ESC itself until the first byte comes */
        size_t at = e->esc[0] == 0x1b ? 0 : e->nesc;
        if (c == 0x1b) {
            e->esc[0] = 0x1b;
            e->nesc = 1;
            return LE_NONE;
        }
        if (at + 1u >= sizeof e->esc) /* longer than any that is known: to its end, for nothing */
            at = sizeof e->esc - 2u;
        e->esc[at] = (char)c;
        e->esc[at + 1u] = '\0';
        e->nesc = at + 1u;
        if ((at == 0 && (c == '[' || c == 'O')) || (at > 0 && e->esc[0] == '[' && (c < 0x40 || c > 0x7e)))
            return LE_NONE; /* more follows */
        {
            int r = sequence(e);
            e->nesc = 0;
            return r;
        }
    }
    switch (c) {
    case 0x1b:
        e->esc[0] = 0x1b;
        e->nesc = 1;
        return LE_NONE;
    case '\r':
    case '\n': return LE_DONE;
    case '\t': return e->secret ? LE_NONE : LE_TAB;
    case 0x01: return go(e, 0);                                   /* ^A */
    case 0x02: return go(e, left_of(e, e->cur));                  /* ^B */
    case 0x03: return LE_BREAK;
    case 0x04: return e->n == 0 ? LE_END : cut(e, e->cur, right_of(e, e->cur));
    case 0x05: return go(e, e->n);                                /* ^E */
    case 0x06: return go(e, right_of(e, e->cur));                 /* ^F */
    case 0x08:
    case 0x7f: return cut(e, left_of(e, e->cur), e->cur);
    case 0x0b: return cut(e, e->cur, e->n);                       /* ^K */
    case 0x0c: return LE_CLEAR;
    case 0x0e: return look_back(e, 1);                            /* ^N */
    case 0x10: return look_back(e, -1);                           /* ^P */
    case 0x15: return cut(e, 0, e->cur);                          /* ^U */
    case 0x17: return cut(e, word_left(e), e->cur);               /* ^W */
    default: break;
    }
    if (c < 0x20 || e->n + 1u >= LE_CAP)
        return LE_NONE;
    memmove(e->line + e->cur + 1u, e->line + e->cur, e->n - e->cur + 1u);
    e->line[e->cur++] = (char)c;
    e->n++;
    return LE_CHANGED;
}

static size_t cells(const char *z, size_t n)
{
    size_t i, k = 0;
    for (i = 0; i < n; i++)
        k += !inside(z[i]);
    return k;
}

/* So many characters on from there. */
static size_t skip(const char *z, size_t n, size_t at, size_t k)
{
    while (at < n && k > 0) {
        at++;
        while (at < n && inside(z[at]))
            at++;
        k--;
    }
    return at;
}

void le_hide(buf *out) { buf_puts(out, "\r\x1b[K"); }

void le_draw(const le *e, const char *prompt, int width, buf *out)
{
    size_t w = width > 20 ? (size_t)width - 1u : 19u; /* the last column would wrap */
    size_t np = strlen(prompt), p = cells(prompt, np), room, at, from = 0, to;
    if (p > w / 2u) { /* at least half of the row is for the line: the end of the prompt says most */
        size_t off = skip(prompt, np, 0, p - w / 2u);
        prompt += off;
        np -= off;
        p = cells(prompt, np);
    }
    room = w - p;
    at = e->secret ? 0 : cells(e->line, e->cur);
    if (at > room) { /* the cursor stays in view, some of what is before it too */
        from = skip(e->line, e->n, 0, at - room);
        at = room;
    }
    to = e->secret ? from : skip(e->line, e->n, from, room);
    le_hide(out);
    buf_put(out, prompt, np);
    buf_put(out, e->line + from, to - from);
    buf_putc(out, '\r');
    if (p + at > 0) {
        char z[24];
        size_t k = sizeof z, v = p + at;
        z[--k] = 'C';
        for (; v > 0; v /= 10u)
            z[--k] = (char)('0' + v % 10u);
        buf_puts(out, "\x1b[");
        buf_put(out, z + k, sizeof z - k);
    }
}
