/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "sweatbox/text.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "text/sweatbox.h"

size_t sbxt_char(slice s)
{
    const unsigned char *p = (const unsigned char *)s.p;
    unsigned char c, lo = 0x80, hi = 0xBF;
    size_t need, k;
    if (s.n == 0)
        return 0;
    c = p[0];
    if (c < 0x80)
        return 1;
    need = c >= 0xC2 && c <= 0xDF ? 2 : (c & 0xF0) == 0xE0 ? 3 : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
    if (c == 0xE0)
        lo = 0xA0;
    else if (c == 0xED)
        hi = 0x9F;
    else if (c == 0xF0)
        lo = 0x90;
    else if (c == 0xF4)
        hi = 0x8F;
    if (need == 0 || s.n < need || p[1] < lo || p[1] > hi)
        return 0;
    for (k = 2; k < need; k++)
        if ((p[k] & 0xC0) != 0x80)
            return 0;
    return need;
}

int sbxt_is_text(slice s)
{
    while (s.n > 0) {
        size_t k = sbxt_char(s);
        char c = s.p[0];
        if (k == 0 || (k == 1 && ((c < 0x20 && c != '\t' && c != '\n' && c != '\r') || c == 0x7F)))
            return 0;
        s = slice_drop(s, k);
    }
    return 1;
}

void sbxt_mend(char *text, size_t cap)
{
    size_t n = strlen(text), k = n;
    if (cap == 0 || n + 1u < cap)
        return;
    while (k > 0 && ((unsigned char)text[k - 1u] & 0xC0) == 0x80)
        k--;
    if (k > 0 && (unsigned char)text[k - 1u] >= 0xC0 && sbxt_char(slice_make(text + k - 1u, n - k + 1u)) == 0)
        text[k - 1u] = '\0'; /* the last character begins there */
    for (n = strlen(text); n > 0 && (text[n - 1u] == ' ' || text[n - 1u] == ','); n--) /* and a word or a list there */
        text[n - 1u] = '\0';
}

void sbxt_fit(char *out, size_t cap, const char *text)
{
    size_t n = strlen(text), k;
    if (cap < sizeof SBXT_MORE + 1u || n < cap) {
        if (n < cap)
            memcpy(out, text, n + 1u);
        else
            snprintf(out, cap, "%s", text);
        sbxt_mend(out, cap);
        return;
    }
    k = cap - sizeof SBXT_MORE - 1u; /* it, a blank before it, and the end */
    for (n = k; n > 0 && text[n] != ' '; n--)
        ;
    if (n == 0) /* one long word */
        for (n = k; n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80; n--)
            ;
    while (n > 0 && (text[n - 1u] == ' ' || text[n - 1u] == ','))
        n--;
    memcpy(out, text, n);
    snprintf(out + n, cap - n, " %s", SBXT_MORE);
}

text_lang sbxt_lang(const sbx_issues *is) { return is != NULL ? is->lang : TEXT_ENGLISH; }

char *sbxt_load(slice in, size_t max, size_t *n, sbx_issues *issues)
{
    const unsigned char *p = (const unsigned char *)in.p;
    size_t i, o = 0;
    char *out;
    *n = 0;
    if (in.n > max) {
        sbx_issue_add(issues, SBX_ERROR, 0, -1, -1, TL(sbxt_lang(issues), sweatbox_reading_too_large),
                      (unsigned)(max / 1024u));
        return NULL;
    }
    if (in.n > 0 && memchr(in.p, '\0', in.n) != NULL) {
        sbx_issue_add(issues, SBX_ERROR, 0, -1, -1,
                      "%s", TL(sbxt_lang(issues), sweatbox_reading_not_text));
        return NULL;
    }
    out = malloc(2u * in.n + 1u);
    if (out == NULL) {
        sbx_issue_add(issues, SBX_ERROR, 0, -1, -1, "%s", TL(sbxt_lang(issues), sweatbox_reading_no_memory));
        return NULL;
    }
    i = in.n >= 3 && memcmp(in.p, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0;
    while (i < in.n) {
        size_t k = sbxt_char(slice_drop(in, i));
        if (k == 0) {
            out[o++] = (char)(0xC0 | (p[i] >> 6));
            out[o++] = (char)(0x80 | (p[i] & 0x3F));
            i++;
            continue;
        }
        while (k-- > 0) {
            out[o++] = p[i] < 0x20 && p[i] != '\t' && p[i] != '\n' && p[i] != '\r' ? ' ' : (char)p[i];
            i++;
        }
    }
    out[o] = '\0';
    *n = o;
    return out;
}

int sbxt_line(slice *rest, slice *line)
{
    size_t i;
    if (rest->n == 0)
        return 0;
    for (i = 0; i < rest->n && rest->p[i] != '\n' && rest->p[i] != '\r'; i++)
        ;
    *line = slice_make(rest->p, i);
    if (i < rest->n)
        i += rest->p[i] == '\r' && i + 1 < rest->n && rest->p[i + 1] == '\n' ? 2u : 1u;
    *rest = slice_drop(*rest, i);
    return 1;
}

slice sbxt_trim(slice s)
{
    while (s.n > 0 && (s.p[0] == ' ' || s.p[0] == '\t'))
        s = slice_drop(s, 1);
    while (s.n > 0 && (s.p[s.n - 1] == ' ' || s.p[s.n - 1] == '\t'))
        s.n--;
    return s;
}

char sbxt_up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c; }

int sbxt_iprefix(slice a, const char *b)
{
    size_t i;
    for (i = 0; b[i] != '\0'; i++)
        if (i >= a.n || sbxt_up(a.p[i]) != sbxt_up(b[i]))
            return 0;
    return 1;
}

int sbxt_ieq(slice a, const char *b) { return strlen(b) == a.n && sbxt_iprefix(a, b); }

int sbxt_icmp(const char *a, const char *b)
{
    while (*a != '\0' && sbxt_up(*a) == sbxt_up(*b)) {
        a++;
        b++;
    }
    return (int)(unsigned char)sbxt_up(*a) - (int)(unsigned char)sbxt_up(*b);
}

int sbxt_copy(char *dst, size_t cap, slice s)
{
    size_t i, n;
    int cut;
    while (s.n > 0 && ((unsigned char)s.p[0] <= ' ' || s.p[0] == 0x7f))
        s = slice_drop(s, 1);
    n = s.n < cap ? s.n : cap - 1u;
    cut = n < s.n;
    while (cut && n > 0 && ((unsigned char)s.p[n] & 0xC0) == 0x80)
        n--;
    for (i = 0; i < n; i++)
        dst[i] = (unsigned char)s.p[i] < 0x20 || s.p[i] == 0x7f ? ' ' : s.p[i];
    while (n > 0 && dst[n - 1u] == ' ')
        n--;
    dst[n] = '\0';
    return cut;
}

int sbxt_copy_up(char *dst, size_t cap, slice s)
{
    int cut = sbxt_copy(dst, cap, s);
    for (; *dst != '\0'; dst++)
        *dst = sbxt_up(*dst);
    return cut;
}

char *sbxt_dup(const char *s, size_t n)
{
    char *p = malloc(n + 1u);
    if (p == NULL)
        return NULL;
    if (n > 0)
        memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

int sbxt_blank(const char *text) { return text == NULL || text[strspn(text, " \t\r\n")] == '\0'; }

int sbxt_same(const char *a, const char *b) { return strcmp(a ? a : "", b ? b : "") == 0; }

double sbxt_round(double v, int decimals)
{
    static const double pow10[] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9};
    double a = fabs(v), ip = floor(a), f;
    if (!(a < 9e15))
        return v == v && a > 0 ? v : 0.0;
    f = floor((a - ip) * pow10[decimals] + 0.5);
    if (f >= pow10[decimals]) {
        ip += 1.0;
        f = 0.0;
    }
    /* in one division where that is exact: then it is what reading its digits gives */
    a = ip < 9e15 / pow10[decimals] ? (ip * pow10[decimals] + f) / pow10[decimals] : ip + f / pow10[decimals];
    return v < 0 && a > 0 ? -a : a;
}

sbx_pt sbxt_round_pt(sbx_pt p)
{
    p.lat = sbxt_round(p.lat, SBX_DEC_PT);
    p.lon = sbxt_round(p.lon, SBX_DEC_PT);
    return p;
}

void sbxt_put_num(buf *b, double v, int min_dec, int max_dec)
{
    size_t start = b->len, dot;
    buf_put_fixed(b, v, max_dec);
    if (b->err || max_dec <= min_dec)
        return;
    dot = b->len - (size_t)max_dec - 1u; /* where the point is */
    if (dot < start || b->p[dot] != '.')
        return;
    while (b->len > dot + 1u + (size_t)min_dec && b->p[b->len - 1u] == '0')
        b->len--;
    if (b->len == dot + 1u)
        b->len--;
    if (b->len == start + 2u && b->p[start] == '-' && b->p[start + 1u] == '0') { /* no "-0" */
        b->len = start;
        buf_putc(b, '0');
    }
}

void sbxt_put_comment_line(buf *b, slice line, const char *eol)
{
    size_t i;
    while (line.n > 0 && (line.p[line.n - 1] == ' ' || line.p[line.n - 1] == '\t'))
        line.n--;
    buf_putc(b, ';');
    /* rulers stay as they are: ";-----" */
    if (line.n > 0 && strchr("-=*#;_+", line.p[0]) == NULL)
        buf_putc(b, ' ');
    for (i = 0; i < line.n; i++)
        buf_putc(b, (unsigned char)line.p[i] < 0x20 && line.p[i] != '\t' ? ' ' : line.p[i]);
    buf_puts(b, eol);
}

void sbxt_put_comment(buf *b, const char *text, const char *eol)
{
    slice rest = slice_cstr(text != NULL ? text : ""), line;
    while (sbxt_line(&rest, &line))
        sbxt_put_comment_line(b, line, eol);
}

slice sbxt_comment(slice line)
{
    line = sbxt_trim(line);
    if (line.n > 0 && line.p[0] == ';')
        line = slice_drop(line, 1);
    if (line.n > 0 && line.p[0] == ' ')
        line = slice_drop(line, 1);
    return line;
}

static int is_word(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

int sbxt_airlines(char *dst, size_t cap, slice s)
{
    size_t o = 0, i = 0;
    int bad = 0;
    while (i < s.n) {
        size_t a = i, k;
        while (i < s.n && is_word(s.p[i]))
            i++;
        k = i - a;
        if (k == 0) { /* what is between two codes */
            if (strchr(", \t|;", s.p[i]) == NULL)
                bad++;
            i++;
            continue;
        }
        if (k < 2 || k > 3 || o + k + 2u > cap) {
            bad++;
            continue;
        }
        if (o > 0)
            dst[o++] = ',';
        for (; a < i; a++)
            dst[o++] = sbxt_up(s.p[a]);
    }
    dst[o] = '\0';
    return bad;
}

const char *sbxt_quote(slice s, char *out, size_t cap)
{
    if (sbxt_copy(out, cap > 41u ? 41u : cap, s) && cap > 44u)
        memcpy(out + strlen(out), "...", 4);
    return out;
}
