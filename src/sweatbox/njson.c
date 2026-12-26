/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* JSON for openfsd's own airport and scenario files. */
#include "sweatbox/njson.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/text.h"
#include "text/sweatbox.h"

#define EXTRA_MEMBERS 64     /* unknown members of one object that are kept */
#define EXTRA_DEPTH 20       /* how deep they may be nested in the file */
#define WIDTH 120
#define RECORD_WIDTH 160     /* of an object with only plain values and lists of them */

/* ---- reading ---------------------------------------------------------------- */

/* No text has more tokens than this. */
static int most_tokens(slice s)
{
    size_t i;
    int n = 1;
    for (i = 0; i < s.n; i++)
        n += s.p[i] == ',' || s.p[i] == ':' || s.p[i] == '[' || s.p[i] == '{';
    return n;
}

static int line_at(nj_doc *d, size_t off)
{
    if (off < d->at) {
        d->at = 0;
        d->line = 1;
    }
    for (; d->at < off && d->at < d->text.n; d->at++)
        if (d->text.p[d->at] == '\n')
            d->line++;
    return d->line;
}

int nj_line(nj_doc *d, int tok)
{
    return tok < 0 || tok >= d->n ? 0 : line_at(d, (size_t)(d->t[tok].raw.p - d->text.p));
}

int nj_open(nj_doc *d, slice text, sbx_issues *is)
{
    int cap = most_tokens(text);
    size_t bad = 0;
    memset(d, 0, sizeof *d);
    d->text = text;
    d->is = is;
    d->lang = sbx_issues_lang(is);
    d->line = 1;
    d->t = malloc((size_t)cap * sizeof *d->t);
    if (d->t == NULL) {
        sbx_issue_add(is, SBX_ERROR, 0, -1, -1, TL(d->lang, sweatbox_file_no_memory));
        return -1;
    }
    d->n = json_parse_at(text, d->t, cap, &bad);
    if (d->n < 0) {
        int line = line_at(d, bad);
        sbx_issue_add(is, SBX_ERROR, line, -1, -1, TL(d->lang, sweatbox_file_json_invalid), line);
    } else if (d->t[0].kind != JSON_OBJECT) {
        sbx_issue_add(is, SBX_ERROR, 1, -1, -1, TL(d->lang, sweatbox_file_json_not_object));
    } else {
        return 0;
    }
    nj_close(d);
    return -1;
}

void nj_close(nj_doc *d)
{
    free(d->t);
    d->t = NULL;
    d->n = 0;
}

void nj_say(nj_doc *d, int severity, int tok, const char *fmt, ...)
{
    char text[400];
    va_list ap;
    int line;
    if (d->is == NULL)
        return;
    va_start(ap, fmt);
    text_vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    sbxt_mend(text, sizeof text);
    /* the line costs a walk: not for those that are only counted */
    line = d->is->n < 500 ? nj_line(d, tok) : 0;
    if (d->where[0] != '\0')
        sbx_issue_add(d->is, severity, line, -1, -1, TL(d->lang, sweatbox_file_json_at_place), d->where, text);
    else
        sbx_issue_add(d->is, severity, line, -1, -1, "%s", text);
}

const char *nj_plain(double v, char *out)
{
    snprintf(out, NJ_NUMBER_MAX, "%g", v);
    return out;
}

/* A token with all in it, without blanks. -1: nested too deeply. */
static int put_token(const json_tok *t, int tok, buf *b)
{
    int end[JSON_MAX_DEPTH + 2], value[JSON_MAX_DEPTH + 2], depth = 0, i;
    for (i = tok; i < t[tok].end; i++) {
        /* a member's name is in an object where a value is not due */
        int in_object, name;
        while (depth > 0 && i >= end[depth - 1]) {
            buf_putc(b, t[value[depth - 1]].kind == JSON_OBJECT ? '}' : ']');
            depth--;
        }
        in_object = depth > 0 && t[value[depth - 1]].kind == JSON_OBJECT;
        if (depth > 0 && b->len > 0 && b->p[b->len - 1u] != '{' && b->p[b->len - 1u] != '[' && b->p[b->len - 1u] != ':')
            buf_putc(b, ',');
        name = in_object && b->len > 0 && b->p[b->len - 1u] != ':';
        if (t[i].kind == JSON_STRING) {
            buf_putc(b, '"');
            buf_put_slice(b, t[i].raw);
            buf_putc(b, '"');
            if (name)
                buf_putc(b, ':');
        } else if (t[i].kind == JSON_OBJECT || t[i].kind == JSON_ARRAY) {
            if (depth >= EXTRA_DEPTH)
                return -1;
            buf_putc(b, t[i].kind == JSON_OBJECT ? '{' : '[');
            value[depth] = i;
            end[depth++] = t[i].end;
        } else {
            buf_put_slice(b, t[i].raw);
        }
    }
    while (depth > 0) {
        depth--;
        buf_putc(b, t[value[depth]].kind == JSON_OBJECT ? '}' : ']');
    }
    return 0;
}

int nj_members(nj_doc *d, int tok, const char *member, const char *const *names, int n, int *at, buf *extra)
{
    int kept[EXTRA_MEMBERS], nk = 0, dropped = 0, i, k;
    char q[48];
    for (k = 0; k < n; k++)
        at[k] = -1;
    if (tok < 0)
        return -1;
    if (d->t[tok].kind != JSON_OBJECT) {
        if (member != NULL)
            nj_say(d, SBX_ERROR, tok, TL(d->lang, sweatbox_file_json_object), member);
        return -1;
    }
    for (i = tok + 1; i < d->t[tok].end; i = d->t[i + 1].end) {
        size_t was;
        for (k = 0; k < n && !slice_eq_cstr(d->t[i].raw, names[k]); k++)
            ;
        if (k < n) {
            if (at[k] < 0)
                at[k] = i + 1;
            else
                nj_say(d, SBX_ERROR, i, TL(d->lang, sweatbox_file_json_twice), names[k]);
            continue;
        }
        for (k = 0; k < nk && !slice_eq(d->t[kept[k]].raw, d->t[i].raw); k++)
            ;
        if (k < nk) {
            nj_say(d, SBX_ERROR, i, TL(d->lang, sweatbox_file_json_twice), sbxt_quote(d->t[i].raw, q, sizeof q));
            continue;
        }
        if (extra == NULL || nk >= EXTRA_MEMBERS) {
            dropped++;
            continue;
        }
        was = extra->len;
        if (extra->len > 0)
            buf_putc(extra, ',');
        buf_putc(extra, '"');
        buf_put_slice(extra, d->t[i].raw);
        buf_puts(extra, "\":");
        if (put_token(d->t, i + 1, extra) != 0) {
            extra->len = was;
            dropped++;
            continue;
        }
        kept[nk++] = i;
    }
    if (dropped > 0)
        nj_say(d, SBX_WARN, tok, TNL(d->lang, sweatbox_file_json_unknown, dropped), dropped);
    return 0;
}

void nj_nest(buf *extra, const char *name, const buf *inner)
{
    if (inner->len == 0)
        return;
    if (extra->len > 0)
        buf_putc(extra, ',');
    json_put_string(extra, name);
    buf_puts(extra, ":{");
    buf_put(extra, inner->p, inner->len);
    buf_putc(extra, '}');
}

char *nj_extra(const buf *extra)
{
    char *s;
    if (extra->len == 0 || extra->err || (s = malloc(extra->len + 3u)) == NULL)
        return NULL;
    s[0] = '{';
    memcpy(s + 1, extra->p, extra->len);
    s[extra->len + 1u] = '}';
    s[extra->len + 2u] = '\0';
    return s;
}

int nj_number(nj_doc *d, int tok, const char *member, double lo, double hi, int decimals, double *out)
{
    char low[NJ_NUMBER_MAX], high[NJ_NUMBER_MAX];
    double v;
    if (tok < 0)
        return -1;
    if (json_double(&d->t[tok], &v) != 0 || !(v >= lo && v <= hi)) {
        if (member != NULL)
            nj_say(d, SBX_ERROR, tok, TL(d->lang, sweatbox_file_json_number), member, nj_plain(lo, low), nj_plain(hi, high));
        return -1;
    }
    *out = sbxt_round(v, decimals);
    return 0;
}

/* A string decoded: malloc'd, *n its length. */
static char *decoded(nj_doc *d, int tok, size_t *n)
{
    const json_tok *t = &d->t[tok];
    char *s = malloc(t->raw.n + 1u);
    if (s != NULL && json_string(t, s, t->raw.n + 1u) != 0) {
        free(s);
        return NULL;
    }
    *n = s != NULL ? strlen(s) : 0;
    return s;
}

int nj_text(nj_doc *d, int tok, const char *member, char *out, size_t cap)
{
    size_t n;
    char *s;
    int was_cut;
    if (tok < 0)
        return -1;
    s = decoded(d, tok, &n);
    if (s == NULL) {
        if (member != NULL)
            nj_say(d, SBX_ERROR, tok, TL(d->lang, sweatbox_file_json_text), member);
        return -1;
    }
    was_cut = sbxt_copy(out, cap, sbxt_trim(slice_make(s, n)));
    free(s);
    if (was_cut && member != NULL)
        nj_say(d, SBX_WARN, tok, TL(d->lang, sweatbox_file_json_text_cut), member);
    return was_cut && member == NULL;
}

int nj_word(nj_doc *d, int tok, const char *member, const char *const *words, int n, int *out)
{
    char list[96];
    int i;
    size_t k = 0;
    if (tok < 0)
        return -1;
    if (d->t[tok].kind == JSON_STRING) {
        for (i = 0; i < n; i++) {
            if (sbxt_ieq(d->t[tok].raw, words[i])) {
                *out = i;
                return 0;
            }
        }
    }
    list[0] = '\0';
    for (i = 0; i + 1 < n && k < sizeof list; i++)
        k += (size_t)snprintf(list + k, sizeof list - k, "%s\"%s\"", i == 0 ? "" : ", ", words[i]);
    nj_say(d, SBX_ERROR, tok, TL(d->lang, sweatbox_file_json_one_of), member, list, words[n - 1]);
    return -1;
}

int nj_point(nj_doc *d, int tok, const char *member, sbx_pt *out)
{
    const json_tok *t = d->t;
    if (tok < 0)
        return -1;
    if (t[tok].kind != JSON_ARRAY || t[tok].size != 2 || t[tok].end != tok + 3 || json_double(&t[tok + 1], &out->lat) != 0 ||
        json_double(&t[tok + 2], &out->lon) != 0 || !(fabs(out->lat) <= 90) || !(fabs(out->lon) <= 180)) {
        if (member != NULL)
            nj_say(d, SBX_ERROR, tok, TL(d->lang, sweatbox_file_json_point), member);
        return -1;
    }
    *out = sbxt_round_pt(*out);
    return 0;
}

int nj_array(nj_doc *d, int tok, const char *member)
{
    if (tok < 0)
        return -1;
    if (d->t[tok].kind == JSON_ARRAY)
        return 0;
    if (member != NULL)
        nj_say(d, SBX_ERROR, tok, TL(d->lang, sweatbox_file_json_list), member);
    return -1;
}

/* One line of text into b: no control characters, no blanks at the end. */
static void clean_line(buf *b, slice s)
{
    while (s.n > 0 && (unsigned char)s.p[s.n - 1u] <= ' ')
        s.n--;
    for (; s.n > 0; s = slice_drop(s, 1))
        buf_putc(b, (unsigned char)s.p[0] < 0x20 && s.p[0] != '\t' ? ' ' : s.p[0]);
}

/* All lines of a text. */
static void clean_lines(buf *b, slice s)
{
    for (;;) {
        const char *lf = s.n > 0 ? memchr(s.p, '\n', s.n) : NULL;
        size_t k = lf ? (size_t)(lf - s.p) : s.n;
        clean_line(b, slice_make(s.p, k));
        if (lf == NULL)
            return;
        buf_putc(b, '\n');
        s = slice_drop(s, k + 1u);
    }
}

char *nj_lines(nj_doc *d, int tok, const char *member)
{
    buf b;
    char *s, *out = NULL;
    size_t n;
    int i, ok = 1;
    if (tok < 0)
        return NULL;
    buf_init(&b, NJ_TEXT_MAX);
    if (d->t[tok].kind == JSON_ARRAY) {
        for (i = tok + 1; ok && i < d->t[tok].end; i = d->t[i].end) {
            s = decoded(d, i, &n);
            ok = s != NULL;
            if (i > tok + 1)
                buf_putc(&b, '\n');
            if (ok)
                clean_lines(&b, slice_make(s, n));
            free(s);
        }
    } else {
        s = decoded(d, tok, &n);
        ok = s != NULL;
        if (ok)
            clean_lines(&b, slice_make(s, n));
        free(s);
    }
    if (!ok)
        nj_say(d, SBX_ERROR, tok, TL(d->lang, sweatbox_file_json_lines), member);
    else if (!b.err)
        out = sbxt_dup(b.p, b.len);
    buf_free(&b);
    return out;
}

/* ---- writing ---------------------------------------------------------------- */

static void comma(buf *b)
{
    char c = b->len > 0 ? b->p[b->len - 1u] : '{';
    if (c != '{' && c != '[' && c != ':')
        buf_putc(b, ',');
}

void nj_key(buf *b, const char *name)
{
    comma(b);
    json_put_string(b, name);
    buf_putc(b, ':');
}

void nj_open_in(buf *b, char bracket)
{
    comma(b);
    buf_putc(b, bracket);
}

void nj_put_text(buf *b, const char *name, const char *s)
{
    nj_key(b, name);
    json_put_string(b, s);
}

void nj_put_number(buf *b, const char *name, double v, int decimals)
{
    nj_key(b, name);
    sbxt_put_num(b, v, 0, decimals);
}

void nj_put_point(buf *b, sbx_pt p)
{
    nj_open_in(b, '[');
    sbxt_put_num(b, p.lat, 0, SBX_DEC_PT);
    buf_putc(b, ',');
    sbxt_put_num(b, p.lon, 0, SBX_DEC_PT);
    buf_putc(b, ']');
}

void nj_put_lines(buf *b, const char *name, const char *text)
{
    buf c;
    slice s;
    int many;
    if (text == NULL)
        return;
    buf_init(&c, NJ_TEXT_MAX);
    clean_lines(&c, slice_cstr(text));
    s = buf_slice(&c);
    many = s.n > 0 && memchr(s.p, '\n', s.n) != NULL;
    nj_key(b, name);
    if (many)
        buf_putc(b, '[');
    for (;;) {
        const char *lf = s.n > 0 ? memchr(s.p, '\n', s.n) : NULL;
        size_t k = lf ? (size_t)(lf - s.p) : s.n;
        if (many)
            comma(b);
        json_put_string_n(b, s.p, k);
        if (lf == NULL)
            break;
        s = slice_drop(s, k + 1u);
    }
    if (many)
        buf_putc(b, ']');
    if (c.err)
        b->err = 1;
    buf_free(&c);
}

void nj_put_list(buf *b, const char *name, const char *list)
{
    nj_key(b, name);
    buf_putc(b, '[');
    while (*list != '\0') {
        size_t n = strcspn(list, ",");
        if (n > 0) {
            comma(b);
            json_put_string_n(b, list, n);
        }
        list += n + (list[n] == ',');
    }
    buf_putc(b, ']');
}

/* The tokens of an extra: malloc'd, or NULL. */
static json_tok *extra_tokens(const char *extra)
{
    slice s = slice_cstr(extra != NULL ? extra : "");
    int cap = most_tokens(s);
    json_tok *t = s.n > 0 ? malloc((size_t)cap * sizeof *t) : NULL;
    if (t != NULL && (json_parse(s, t, cap) < 0 || t[0].kind != JSON_OBJECT)) {
        free(t);
        return NULL;
    }
    return t;
}

int nj_has_extra(const char *extra, const char *section)
{
    json_tok *t = extra_tokens(extra);
    int i = t != NULL ? json_get(t, 0, section) : -1, has = i >= 0 && t[i].kind == JSON_OBJECT && t[i].size > 0;
    free(t);
    return has;
}

static int in_list(slice word, const char *list)
{
    while (*list != '\0') {
        size_t n = strcspn(list, " ");
        if (n == word.n && memcmp(list, word.p, n) == 0)
            return 1;
        list += n + (list[n] == ' ');
    }
    return 0;
}

static void put_members(buf *b, const json_tok *t, int obj, const char *except)
{
    int i;
    if (obj < 0 || t[obj].kind != JSON_OBJECT)
        return;
    for (i = obj + 1; i < t[obj].end; i = t[i + 1].end) {
        size_t was = b->len;
        if (except != NULL && in_list(t[i].raw, except))
            continue;
        comma(b);
        buf_putc(b, '"');
        buf_put_slice(b, t[i].raw);
        buf_puts(b, "\":");
        if (put_token(t, i + 1, b) != 0)
            b->len = was;
    }
}

void nj_put_extra(buf *b, const char *extra, const char *section, const char *nested)
{
    json_tok *t = extra_tokens(extra);
    if (t != NULL)
        put_members(b, t, section != NULL ? json_get(t, 0, section) : 0, section != NULL ? NULL : nested);
    free(t);
}

void nj_put_extra_of(buf *b, const char *extra, const char *section, const char *name)
{
    json_tok *t = extra_tokens(extra);
    if (t != NULL)
        put_members(b, t, json_get(t, json_get(t, 0, section), name), NULL);
    free(t);
}

void nj_swap_ends(char **extra)
{
    json_tok *t = extra_tokens(*extra);
    int k, ends = t != NULL ? json_get(t, 0, "ends") : -1;
    char *s;
    if (ends >= 0) {
        buf x, both, one;
        buf_init(&x, NJ_TEXT_MAX);
        buf_init(&both, NJ_TEXT_MAX);
        buf_init(&one, NJ_TEXT_MAX);
        put_members(&x, t, 0, "ends");
        for (k = 0; k < 2; k++) {
            buf_reset(&one);
            put_members(&one, t, json_get(t, ends, k ? "0" : "1"), NULL);
            nj_nest(&both, k ? "1" : "0", &one);
        }
        nj_nest(&x, "ends", &both);
        if (!both.err && !one.err && (s = nj_extra(&x)) != NULL) {
            free(*extra);
            *extra = s;
        }
        buf_free(&x);
        buf_free(&both);
        buf_free(&one);
    }
    free(t);
}

/* ---- the layout --------------------------------------------------------------- */

typedef struct {
    const json_tok *t;
    int *w;                  /* how wide each token is on one line */
    int dense;               /* no blanks between the values */
    int *flat;               /* 1: only plain values in it; or of an array: 2, only lists of those (points).
                              * 3: an object of plain values and lists of them */
    buf *out;
} layout;

static int characters(slice s)
{
    size_t i;
    int n = 0;
    for (i = 0; i < s.n; i++)
        n += ((unsigned char)s.p[i] & 0xC0) != 0x80;
    return n;
}

static void measure(layout *l, int n)
{
    int i, k;
    for (i = n - 1; i >= 0; i--) { /* what is inside comes after it */
        const json_tok *t = &l->t[i];
        int w = 2, all_plain = 1, all_short = 1;
        l->flat[i] = 0;
        if (t->kind != JSON_OBJECT && t->kind != JSON_ARRAY) {
            l->w[i] = characters(t->raw) + (t->kind == JSON_STRING ? 2 : 0);
            continue;
        }
        for (k = i + 1; k < t->end;) {
            int box;
            if (t->kind == JSON_OBJECT) {
                w += l->w[k] + 2;
                k++;
            }
            box = l->t[k].kind == JSON_OBJECT || l->t[k].kind == JSON_ARRAY;
            if (box)
                all_plain = 0;
            if (l->t[k].kind == JSON_OBJECT || (box && l->flat[k] != 1))
                all_short = 0;
            w += l->w[k] + (l->t[k].end < t->end ? 2 : 0);
            if (w > 1000000)
                w = 1000000;
            k = l->t[k].end;
        }
        l->w[i] = w;
        l->flat[i] = t->kind == JSON_OBJECT ? (all_short ? 3 : 0) : all_plain ? 1 : all_short ? 2 : 0;
    }
}

static void put_blanks(buf *b, int n)
{
    buf_putc(b, '\n');
    while (n-- > 0)
        buf_putc(b, ' ');
}

/* On one line. Not deeper than JSON_MAX_DEPTH, as the parser has seen to. */
static void put_line(layout *l, int i)
{
    const json_tok *t = &l->t[i];
    int k;
    if (t->kind == JSON_OBJECT || t->kind == JSON_ARRAY) {
        buf_putc(l->out, t->kind == JSON_OBJECT ? '{' : '[');
        for (k = i + 1; k < t->end;) {
            if (k > i + 1)
                buf_puts(l->out, l->dense ? "," : ", ");
            if (t->kind == JSON_OBJECT) {
                put_line(l, k++);
                buf_puts(l->out, l->dense ? ":" : ": ");
            }
            put_line(l, k);
            k = l->t[k].end;
        }
        buf_putc(l->out, t->kind == JSON_OBJECT ? '}' : ']');
        return;
    }
    if (t->kind == JSON_STRING)
        buf_putc(l->out, '"');
    buf_put_slice(l->out, t->raw);
    if (t->kind == JSON_STRING)
        buf_putc(l->out, '"');
}

/* At column col, indented by in; `after` more characters follow on the line. */
static void put_value(layout *l, int i, int in, int col, int after, int whole)
{
    const json_tok *t = &l->t[i];
    int k, x, width = l->flat[i] == 3 ? RECORD_WIDTH : WIDTH;
    if ((t->kind != JSON_OBJECT && t->kind != JSON_ARRAY) || t->end == i + 1 || (!whole && col + l->w[i] + after <= width)) {
        put_line(l, i);
        return;
    }
    buf_putc(l->out, t->kind == JSON_OBJECT ? '{' : '[');
    if (l->flat[i] == 1 || l->flat[i] == 2) {
        /* points and numbers fill the lines */
        for (k = i + 1, x = WIDTH; k < t->end; k = l->t[k].end) {
            int last = l->t[k].end >= t->end, w = l->w[k] + !last;
            if (k > i + 1 && x + 1 + w <= WIDTH) {
                buf_putc(l->out, ' ');
                x += 1 + w;
            } else {
                put_blanks(l->out, in + 2);
                x = in + 2 + w;
            }
            put_line(l, k);
            if (!last)
                buf_putc(l->out, ',');
        }
    } else {
        for (k = i + 1; k < t->end;) {
            x = in + 2;
            put_blanks(l->out, in + 2);
            if (t->kind == JSON_OBJECT) {
                put_line(l, k);
                buf_puts(l->out, ": ");
                x += l->w[k++] + 2;
            }
            put_value(l, k, in + 2, x, l->t[k].end < t->end, 0);
            k = l->t[k].end;
            if (k < t->end)
                buf_putc(l->out, ',');
        }
    }
    put_blanks(l->out, in);
    buf_putc(l->out, t->kind == JSON_OBJECT ? '}' : ']');
}

/* Each record on a line of its own, whatever its length. */
static void put_records(layout *l, int i)
{
    const json_tok *t = &l->t[i];
    int k, v;
    buf_putc(l->out, '{');
    for (k = i + 1; k < t->end; k = l->t[k + 1].end) {
        if (k > i + 1)
            buf_puts(l->out, ",\n");
        put_line(l, k);
        buf_putc(l->out, ':');
        if (l->t[k + 1].kind == JSON_ARRAY && l->flat[k + 1] == 0) {
            buf_puts(l->out, "[\n");
            for (v = k + 2; v < l->t[k + 1].end; v = l->t[v].end) {
                if (v > k + 2)
                    buf_puts(l->out, ",\n");
                put_line(l, v);
            }
            buf_puts(l->out, "\n]");
        } else if (l->t[k + 1].kind == JSON_OBJECT && l->flat[k + 1] == 0 && i == 0) {
            put_records(l, k + 1); /* the airport of a scenario: no deeper */
        } else {
            put_line(l, k + 1);
        }
    }
    buf_putc(l->out, '}');
}

int nj_layout(slice compact, int dense, buf *out)
{
    int cap = most_tokens(compact), n, rc = -1;
    json_tok *t = malloc((size_t)cap * sizeof *t);
    layout l;
    l.t = t;
    l.out = out;
    l.dense = dense;
    l.w = malloc((size_t)cap * sizeof *l.w);
    l.flat = malloc((size_t)cap * sizeof *l.flat);
    if (t != NULL && l.w != NULL && l.flat != NULL && (n = json_parse(compact, t, cap)) > 0) {
        measure(&l, n);
        if (dense)
            put_records(&l, 0);
        else
            put_value(&l, 0, 0, 0, 0, 1);
        buf_putc(out, '\n');
        rc = out->err ? -1 : 0;
    }
    free(t);
    free(l.w);
    free(l.flat);
    return rc;
}
