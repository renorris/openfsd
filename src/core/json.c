/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "core/json.h"

#include <float.h>
#include <math.h>
#include <string.h>

typedef struct {
    const char *p, *end;
    json_tok *toks;
    int cap, n;
} parser;

static void skip_ws(parser *ps)
{
    while (ps->p < ps->end && (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r'))
        ps->p++;
}

static int new_tok(parser *ps, json_kind k, const char *start, size_t len)
{
    json_tok *t;
    if (ps->n >= ps->cap)
        return -1;
    t = &ps->toks[ps->n];
    t->kind = k;
    t->raw = slice_make(start, len);
    t->size = 0;
    t->end = ps->n + 1;
    return ps->n++;
}

static int parse_value(parser *ps, int depth);

static int parse_string_raw(parser *ps, const char **start, size_t *len)
{
    const char *s;
    if (ps->p >= ps->end || *ps->p != '"')
        return -1;
    s = ++ps->p;
    while (ps->p < ps->end && *ps->p != '"') {
        unsigned char c = (unsigned char)*ps->p;
        if (c < 0x20)
            return -1;
        if (c == '\\') {
            ps->p++;
            if (ps->p >= ps->end)
                return -1;
            if (*ps->p == 'u') {
                int i;
                for (i = 1; i <= 4; i++) {
                    char h;
                    if (ps->p + i >= ps->end)
                        return -1;
                    h = ps->p[i];
                    if (!((h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') || (h >= 'A' && h <= 'F')))
                        return -1;
                }
                ps->p += 4;
            } else if (*ps->p == '\0' || !strchr("\"\\/bfnrt", *ps->p)) {
                /* strchr matches the terminator, so test NUL first: an
                 * escaped NUL would decode to an embedded '\0'. */
                return -1;
            }
        }
        ps->p++;
    }
    if (ps->p >= ps->end)
        return -1;
    *start = s;
    *len = (size_t)(ps->p - s);
    ps->p++;
    return 0;
}

static int parse_container(parser *ps, int depth, int is_obj)
{
    int idx = new_tok(ps, is_obj ? JSON_OBJECT : JSON_ARRAY, ps->p, 1), count = 0;
    char close = is_obj ? '}' : ']';
    if (idx < 0 || depth > JSON_MAX_DEPTH)
        return -1;
    ps->p++;
    skip_ws(ps);
    if (ps->p < ps->end && *ps->p == close) {
        ps->p++;
        ps->toks[idx].end = ps->n;
        return idx;
    }
    for (;;) {
        skip_ws(ps);
        if (is_obj) {
            const char *s;
            size_t len;
            if (parse_string_raw(ps, &s, &len) != 0 || new_tok(ps, JSON_STRING, s, len) < 0)
                return -1;
            skip_ws(ps);
            if (ps->p >= ps->end || *ps->p != ':')
                return -1;
            ps->p++;
        }
        if (parse_value(ps, depth + 1) < 0)
            return -1;
        count++;
        skip_ws(ps);
        if (ps->p >= ps->end)
            return -1;
        if (*ps->p == ',') {
            ps->p++;
            continue;
        }
        if (*ps->p != close)
            return -1;
        ps->p++;
        break;
    }
    ps->toks[idx].size = count;
    ps->toks[idx].end = ps->n;
    return idx;
}

static int is_digit_at(const parser *ps)
{
    return ps->p < ps->end && *ps->p >= '0' && *ps->p <= '9';
}

/* RFC 8259 number: -? (0 | [1-9][0-9]*) (.[0-9]+)? ([eE][+-]?[0-9]+)? */
static int parse_number(parser *ps)
{
    if (ps->p < ps->end && *ps->p == '-')
        ps->p++;
    if (!is_digit_at(ps))
        return -1;
    if (*ps->p++ != '0')
        while (is_digit_at(ps))
            ps->p++;
    if (ps->p < ps->end && *ps->p == '.') {
        ps->p++;
        if (!is_digit_at(ps))
            return -1;
        while (is_digit_at(ps))
            ps->p++;
    }
    if (ps->p < ps->end && (*ps->p == 'e' || *ps->p == 'E')) {
        ps->p++;
        if (ps->p < ps->end && (*ps->p == '+' || *ps->p == '-'))
            ps->p++;
        if (!is_digit_at(ps))
            return -1;
        while (is_digit_at(ps))
            ps->p++;
    }
    return 0;
}

static int parse_value(parser *ps, int depth)
{
    const char *s;
    size_t len;
    skip_ws(ps);
    if (ps->p >= ps->end)
        return -1;
    switch (*ps->p) {
    case '{': return parse_container(ps, depth, 1);
    case '[': return parse_container(ps, depth, 0);
    case '"':
        if (parse_string_raw(ps, &s, &len) != 0)
            return -1;
        return new_tok(ps, JSON_STRING, s, len);
    case 't':
        if (ps->end - ps->p < 4 || memcmp(ps->p, "true", 4) != 0)
            return -1;
        ps->p += 4;
        return new_tok(ps, JSON_TRUE, ps->p - 4, 4);
    case 'f':
        if (ps->end - ps->p < 5 || memcmp(ps->p, "false", 5) != 0)
            return -1;
        ps->p += 5;
        return new_tok(ps, JSON_FALSE, ps->p - 5, 5);
    case 'n':
        if (ps->end - ps->p < 4 || memcmp(ps->p, "null", 4) != 0)
            return -1;
        ps->p += 4;
        return new_tok(ps, JSON_NULL, ps->p - 4, 4);
    default:
        s = ps->p;
        if (parse_number(ps) != 0)
            return -1;
        return new_tok(ps, JSON_NUMBER, s, (size_t)(ps->p - s));
    }
}

int json_parse(slice in, json_tok *toks, int cap) { return json_parse_at(in, toks, cap, NULL); }

int json_parse_at(slice in, json_tok *toks, int cap, size_t *bad)
{
    parser ps;
    int ok;
    ps.p = in.p;
    ps.end = in.n > 0 ? in.p + in.n : in.p; /* p may be NULL then */
    ps.toks = toks;
    ps.cap = cap;
    ps.n = 0;
    ok = parse_value(&ps, 0) >= 0;
    if (ok)
        skip_ws(&ps);
    if (ok && ps.p == ps.end)
        return ps.n;
    if (bad != NULL)
        *bad = ps.p == NULL ? 0 : (size_t)((ps.p < ps.end ? ps.p : ps.end) - in.p);
    return -1;
}

int json_get(const json_tok *toks, int obj, const char *key)
{
    int i, k;
    if (obj < 0 || toks[obj].kind != JSON_OBJECT)
        return -1;
    i = obj + 1;
    for (k = 0; k < toks[obj].size; k++) {
        /* Keys never contain escapes we care about: compare raw. */
        if (slice_eq_cstr(toks[i].raw, key))
            return i + 1;
        i = toks[i + 1].end;
    }
    return -1;
}

int json_at(const json_tok *toks, int arr, int idx)
{
    int i, k;
    if (arr < 0 || toks[arr].kind != JSON_ARRAY || idx < 0 || idx >= toks[arr].size)
        return -1;
    i = arr + 1;
    for (k = 0; k < idx; k++)
        i = toks[i].end;
    return i;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return c - 'A' + 10;
}

static int put_utf8(char *out, size_t cap, size_t *o, unsigned long cp)
{
    unsigned char tmp[4];
    size_t n, i;
    if (cp < 0x80) {
        tmp[0] = (unsigned char)cp;
        n = 1;
    } else if (cp < 0x800) {
        tmp[0] = (unsigned char)(0xC0 | (cp >> 6));
        tmp[1] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        tmp[0] = (unsigned char)(0xE0 | (cp >> 12));
        tmp[1] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[2] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        tmp[0] = (unsigned char)(0xF0 | (cp >> 18));
        tmp[1] = (unsigned char)(0x80 | ((cp >> 12) & 0x3F));
        tmp[2] = (unsigned char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[3] = (unsigned char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    if (*o + n >= cap)
        return -1;
    for (i = 0; i < n; i++)
        out[(*o)++] = (char)tmp[i];
    return 0;
}

int json_string(const json_tok *t, char *out, size_t cap)
{
    size_t i, o = 0;
    const char *p = t->raw.p;
    if (t->kind != JSON_STRING || cap == 0)
        return -1;
    for (i = 0; i < t->raw.n; i++) {
        char c = p[i];
        if (c == '\\') {
            char e = p[++i];
            unsigned long cp;
            switch (e) {
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'u':
                cp = (unsigned long)(hexval(p[i + 1]) << 12 | hexval(p[i + 2]) << 8 | hexval(p[i + 3]) << 4 |
                                     hexval(p[i + 4]));
                i += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < t->raw.n && p[i + 1] == '\\' && p[i + 2] == 'u') {
                    unsigned long lo = (unsigned long)(hexval(p[i + 3]) << 12 | hexval(p[i + 4]) << 8 |
                                                       hexval(p[i + 5]) << 4 | hexval(p[i + 6]));
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        i += 6;
                    }
                }
                if (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF))
                    return -1;
                if (put_utf8(out, cap, &o, cp) != 0)
                    return -1;
                continue;
            default: c = e; break;
            }
        }
        if (o + 1 >= cap)
            return -1;
        out[o++] = c;
    }
    out[o] = '\0';
    return 0;
}

int json_int(const json_tok *t, int64_t min, int64_t max, int64_t *out)
{
    int64_t v;
    if (t->kind != JSON_NUMBER || slice_to_i64(t->raw, &v) != 0 || v < min || v > max)
        return -1;
    *out = v;
    return 0;
}

int json_double(const json_tok *t, double *out)
{
    size_t i;
    double v, scale = 1;
    int down, e = 0;
    if (t->kind != JSON_NUMBER)
        return -1;
    for (i = 0; i < t->raw.n && t->raw.p[i] != 'e' && t->raw.p[i] != 'E'; i++)
        ;
    if (slice_to_double(slice_make(t->raw.p, i), &v) != 0)
        return -1;
    if (i < t->raw.n) {
        i++;
        down = t->raw.p[i] == '-';
        if (t->raw.p[i] == '-' || t->raw.p[i] == '+')
            i++;
        for (; i < t->raw.n; i++)
            if (e < 1000)
                e = 10 * e + (t->raw.p[i] - '0');
        while (e-- > 0 && scale <= DBL_MAX / 10)
            scale *= 10;
        if (v != 0)
            v = e >= 0 ? (down ? 0 : HUGE_VAL) : down ? v / scale : v * scale;
        if (!(v >= -DBL_MAX && v <= DBL_MAX))
            return -1;
    }
    *out = v;
    return 0;
}

int json_bool(const json_tok *t, int *out)
{
    if (t->kind == JSON_TRUE)
        *out = 1;
    else if (t->kind == JSON_FALSE)
        *out = 0;
    else
        return -1;
    return 0;
}

/* Length of the well-formed UTF-8 sequence at p (RFC 3629 table 3-7: no
 * overlongs, no surrogates, nothing above U+10FFFF), or 0 if it is not one. */
static size_t utf8_seq_len(const unsigned char *p, size_t avail)
{
    unsigned char c = p[0], lo = 0x80, hi = 0xBF;
    size_t need, k;
    if (c >= 0xC2 && c <= 0xDF)
        need = 2;
    else if (c >= 0xE0 && c <= 0xEF)
        need = 3;
    else if (c >= 0xF0 && c <= 0xF4)
        need = 4;
    else
        return 0;
    if (c == 0xE0)
        lo = 0xA0;
    else if (c == 0xED)
        hi = 0x9F;
    else if (c == 0xF0)
        lo = 0x90;
    else if (c == 0xF4)
        hi = 0x8F;
    if (avail < need || p[1] < lo || p[1] > hi)
        return 0;
    for (k = 2; k < need; k++)
        if ((p[k] & 0xC0) != 0x80)
            return 0;
    return need;
}

void json_put_string_n(buf *b, const char *s, size_t n)
{
    static const char hex[] = "0123456789abcdef";
    size_t i;
    buf_putc(b, '"');
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"': buf_puts(b, "\\\""); break;
        case '\\': buf_puts(b, "\\\\"); break;
        case '\n': buf_puts(b, "\\n"); break;
        case '\r': buf_puts(b, "\\r"); break;
        case '\t': buf_puts(b, "\\t"); break;
        default:
            if (c < 0x20 || c == 0x7f) {
                char e[6] = {'\\', 'u', '0', '0', 0, 0};
                e[4] = hex[c >> 4];
                e[5] = hex[c & 15];
                buf_put(b, e, 6);
            } else if (c >= 0x80) {
                /* FSD text is Latin-1; re-encode bytes that are not valid
                 * UTF-8 so the output is always valid JSON. */
                size_t need = utf8_seq_len((const unsigned char *)s + i, n - i);
                if (need > 0) {
                    buf_put(b, s + i, need);
                    i += need - 1u;
                } else {
                    buf_putc(b, (char)(0xC0 | (c >> 6)));
                    buf_putc(b, (char)(0x80 | (c & 0x3F)));
                }
            } else {
                buf_putc(b, (char)c);
            }
        }
    }
    buf_putc(b, '"');
}

void json_put_string(buf *b, const char *s) { json_put_string_n(b, s ? s : "", s ? strlen(s) : 0); }
