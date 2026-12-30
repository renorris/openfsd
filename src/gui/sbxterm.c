/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* See sbxterm.h. */
#include "gui/sbxterm.h"

#include <string.h>

#include "core/json.h"
#include "core/slice.h"
#include "gui/model.h"
#include "gui/sbxfiled.h"
#include "text/gui.h"

/* ---- words -------------------------------------------------------------------------- */

static const st_word words[ST_WORDS] = {
    {"put", "upload send", "FILE [as NAME]", TR(gui_terminal_words_put)},
    {"use", "load", "FILE [as NAME]", TR(gui_terminal_words_use)},
    {"get", "download", "airport|scenario|saved|navdata NAME [as FILE]", TR(gui_terminal_words_get)},
    {"watch", "", "[WORD|off]", TR(gui_terminal_words_watch)},
    {"wait", "", "SECONDS [for WORD]", TR(gui_terminal_words_wait)},
    {"run", "", "FILE", TR(gui_terminal_words_run)},
    {"quit", "exit", "", TR(gui_terminal_words_quit)},
};

const st_word *st_word_at(int i) { return i >= 0 && i < ST_WORDS ? &words[i] : NULL; }

static int blank(char c) { return c == ' ' || c == '\t'; }
static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

static int same(const char *z, const char *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (z[i] == '\0' || low(z[i]) != low(p[i]))
            return 0;
    return z[n] == '\0';
}

static int begins(const char *z, const char *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (z[i] == '\0' || low(z[i]) != low(p[i]))
            return 0;
    return 1;
}

int st_word_find(const char *s, size_t n)
{
    int i;
    for (i = 0; i < ST_WORDS && n > 0; i++) {
        const char *p = words[i].also;
        if (same(words[i].name, s, n))
            return i;
        while (*p != '\0') {
            size_t k = strcspn(p, " ");
            if (k == n && begins(p, s, n))
                return i;
            p += k + (p[k] == ' ');
        }
    }
    return -1;
}

int st_line_word(const char *line)
{
    size_t n;
    int w;
    while (blank(*line))
        line++;
    for (n = 0; line[n] != '\0' && !blank(line[n]);)
        n++;
    w = st_word_find(line, n);
    if (w == ST_QUIT && !same(words[w].name, line, n)) {
        while (blank(line[n]))
            n++;
        return line[n] == '\0' ? w : -1;
    }
    return w;
}

static int no(char *err, size_t cap, const char *why)
{
    gm_str s;
    gm_str_init(&s, err, cap);
    gm_str_puts(&s, why);
    return -1;
}

static int how(int w, char *err, size_t cap)
{
    char z[80];
    gm_str s;
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, words[w].name);
    gm_str_puts(&s, words[w].params[0] != '\0' ? " " : "");
    gm_str_puts(&s, words[w].params);
    gm_str_init(&s, err, cap);
    gm_str_fmt(&s, T(gui_terminal_write_so), z);
    return -1;
}

/* p..p+n without blanks around it, and without quotes that are around all of it. */
static int part(const char *p, size_t n, char *out, size_t cap)
{
    while (n > 0 && blank(p[0])) {
        p++;
        n--;
    }
    while (n > 0 && blank(p[n - 1u]))
        n--;
    if (n >= 2u && (p[0] == '"' || p[0] == '\'') && p[n - 1u] == p[0]) {
        p++;
        n -= 2u;
    }
    if (n >= cap)
        return -1;
    memcpy(out, p, n);
    out[n] = '\0';
    return 0;
}

/* The last " as " outside quotes, or NULL. */
static const char *as_of(const char *z)
{
    const char *at = NULL;
    char q = '\0';
    for (; *z != '\0'; z++) {
        if (q != '\0') {
            if (*z == q)
                q = '\0';
        } else if (*z == '"')
            q = *z;
        else if (blank(z[0]) && low(z[1]) == 'a' && low(z[2]) == 's' && blank(z[3]))
            at = z;
    }
    return at;
}

static const char *next_word(const char **p, size_t *n)
{
    const char *w;
    while (blank(**p))
        (*p)++;
    w = *p;
    while (**p != '\0' && !blank(**p))
        (*p)++;
    *n = (size_t)(*p - w);
    while (blank(**p))
        (*p)++;
    return w;
}

static const struct {
    const char *word;
    int kind;
} kinds[] = {{"airport", V2_SBX_F_AIRPORT}, {"scenario", V2_SBX_F_SCENARIO}, {"saved", V2_SBX_F_SAVED}, {"navdata", V2_SBX_F_NAVDATA}};

int st_parse(const char *cmd, st_do *o, char *err, size_t cap)
{
    const char *p = cmd, *w, *as;
    size_t n, i;
    memset(o, 0, sizeof *o);
    w = next_word(&p, &n);
    o->word = st_word_find(w, n);
    switch (o->word) {
    case ST_GET:
        w = next_word(&p, &n);
        for (i = 0; i < sizeof kinds / sizeof kinds[0]; i++)
            if (same(kinds[i].word, w, n))
                o->kind = kinds[i].kind;
        if (o->kind == 0)
            return how(ST_GET, err, cap);
        /* fall through */
    case ST_PUT:
    case ST_USE:
        as = as_of(p);
        if (part(p, as != NULL ? (size_t)(as - p) : strlen(p), o->a, sizeof o->a) != 0 ||
            (as != NULL && part(as + 4, strlen(as + 4), o->b, sizeof o->b) != 0))
            return no(err, cap, T(gui_sweatbox_line_too_long));
        return o->a[0] == '\0' || (as != NULL && o->b[0] == '\0') ? how(o->word, err, cap) : 0;
    case ST_RUN:
        if (part(p, strlen(p), o->a, sizeof o->a) != 0)
            return no(err, cap, T(gui_sweatbox_line_too_long));
        return o->a[0] == '\0' ? how(ST_RUN, err, cap) : 0;
    case ST_WATCH:
        o->none = same("off", p, strlen(p));
        if (part(p, strlen(p), o->a, sizeof o->a) != 0)
            return no(err, cap, T(gui_sweatbox_line_too_long));
        return 0;
    case ST_WAIT:
        w = next_word(&p, &n);
        if (n == 0 || slice_to_double(slice_make(w, n), &o->seconds) != 0)
            return how(ST_WAIT, err, cap);
        if (!(o->seconds >= 0.0 && o->seconds <= 86400.0))
            return no(err, cap, T(gui_terminal_wait_range));
        if (*p == '\0')
            return 0;
        w = next_word(&p, &n);
        if (!same("for", w, n) || *p == '\0')
            return how(ST_WAIT, err, cap);
        if (low(p[0]) == 'n' && low(p[1]) == 'o' && blank(p[2])) {
            o->none = 1;
            p += 3;
        }
        if (part(p, strlen(p), o->a, sizeof o->a) != 0)
            return no(err, cap, T(gui_sweatbox_line_too_long));
        return o->a[0] == '\0' ? how(ST_WAIT, err, cap) : 0;
    case ST_QUIT:
        return *p != '\0' ? how(ST_QUIT, err, cap) : 0;
    default:
        return no(err, cap, T(gui_terminal_not_own));
    }
}

/* ---- completion ----------------------------------------------------------------------- */

static void offer(sct_hint *h, const char *text, const char *tail, const char *a, const char *b)
{
    gm_str s;
    if (h->n == SCT_OFFERS) {
        h->more++;
        return;
    }
    gm_str_init(&s, h->v[h->n].text, sizeof h->v[0].text);
    gm_str_puts(&s, text);
    gm_str_puts(&s, tail);
    gm_str_init(&s, h->v[h->n++].note, sizeof h->v[0].note);
    gm_str_puts(&s, a);
    gm_str_puts(&s, a[0] != '\0' && b[0] != '\0' ? "  " : "");
    gm_str_puts(&s, b);
}

void st_complete(const char *line, size_t cursor, const sct_names *x, sct_hint *h, long *file)
{
    const char *p = line, *q, *w, *as;
    char one[V2_SBX_LINE_MAX + 1];
    size_t n, i, end = strlen(line);
    int word;
    *file = -1;
    if (cursor > end)
        cursor = end;
    sct_complete(line, cursor, x, h);
    for (q = p; (q = sbx_cmd_split(q, one, sizeof one)) != NULL && (size_t)(q - line) <= cursor;)
        p = q;
    while (blank(*p) && (size_t)(p - line) < cursor)
        p++;
    for (n = 0; (size_t)(p - line) + n < cursor && !blank(p[n]);)
        n++;
    if ((size_t)(p - line) + n == cursor) { /* the first word is being written */
        for (word = 0; word < ST_WORDS && n > 0; word++)
            if (begins(words[word].name, p, n) && h->from == (size_t)(p - line))
                offer(h, words[word].name, words[word].params[0] != '\0' ? " " : "", words[word].params, text_get(text_lang_now, words[word].help));
        return;
    }
    word = st_word_find(p, n);
    if (word < 0 || (word == ST_QUIT && !same(words[word].name, p, n))) /* "exit " goes on with a taxiway */
        return;
    memset(h, 0, sizeof *h);
    w = p + n;
    while (blank(*w) && (size_t)(w - line) < cursor)
        w++;
    if (word == ST_GET) {
        const char *k = w;
        int kind = 0;
        for (n = 0; (size_t)(k - line) + n < cursor && !blank(k[n]);)
            n++;
        if ((size_t)(k - line) + n == cursor) {
            h->from = (size_t)(k - line);
            for (h->to = cursor; line[h->to] != '\0' && !blank(line[h->to]);)
                h->to++;
            for (i = 0; i < sizeof kinds / sizeof kinds[0]; i++)
                if (begins(kinds[i].word, k, n))
                    offer(h, kinds[i].word, " ", "", "");
            return;
        }
        for (i = 0; i < sizeof kinds / sizeof kinds[0]; i++)
            if (same(kinds[i].word, k, n))
                kind = kinds[i].kind;
        for (w = k + n; blank(*w) && (size_t)(w - line) < cursor;)
            w++;
        as = as_of(w);
        if (as != NULL && (size_t)(as + 4 - line) <= cursor) {
            *file = (long)(as + 4 - line);
            return;
        }
        h->from = (size_t)(w - line);
        h->to = end;
        for (i = 0; x != NULL && x->v != NULL && i < x->v->nfiles; i++)
            if (x->v->files[i].kind == kind && begins(x->v->files[i].name, w, cursor - h->from))
                offer(h, x->v->files[i].name, "", x->v->files[i].icao, "");
    } else if (word == ST_PUT || word == ST_USE) {
        as = as_of(w);
        if (as == NULL || (size_t)(as - line) >= cursor)
            *file = (long)(w - line);
    } else if (word == ST_RUN)
        *file = (long)(w - line);
}

size_t st_take_common(char *line, size_t cap, size_t cursor, const sct_hint *h)
{
    sct_hint one;
    size_t i, k;
    if (h->n == 0)
        return 0;
    one = *h;
    for (i = 1; i < h->n; i++) {
        for (k = 0; one.v[0].text[k] != '\0' && low(one.v[0].text[k]) == low(h->v[i].text[k]); k++) {
        }
        while (k > 0 && ((unsigned char)one.v[0].text[k] & 0xC0u) == 0x80u) /* not half a character */
            k--;
        one.v[0].text[k] = '\0';
    }
    if ((h->n > 1u || h->more > 0) && strlen(one.v[0].text) <= cursor - h->from)
        return 0;
    if (h->more > 0) /* the ones that are not listed may begin otherwise */
        return 0;
    one.n = 1;
    return sct_take(line, cap, &one, 0);
}

/* ---- text ------------------------------------------------------------------------------- */

#define RED "\x1b[1;31m"
#define YELLOW "\x1b[33m"
#define CYAN "\x1b[36m"
#define FAINT "\x1b[2m"
#define BOLD "\x1b[1m"
#define PLAIN "\x1b[0m"

void st_clean(buf *out, const char *z, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)z[i];
        if (c == 0xC2u && i + 1u < n && (unsigned char)z[i + 1u] >= 0x80u && (unsigned char)z[i + 1u] < 0xA0u) {
            buf_putc(out, '?'); /* C1: 0x9B begins a sequence too */
            i++;
        } else
            buf_putc(out, c == '\t' ? ' ' : c < 0x20u || c == 0x7Fu ? '?' : (char)c);
    }
}

static void clean(buf *out, const char *z) { st_clean(out, z, strlen(z)); }

void st_wrap(buf *out, const char *z, size_t n, int width)
{
    size_t w = width > 24 ? (size_t)width - 1u : 23u, col = 0, i = 0;
    while (i < n) {
        size_t e = i, cells = 0, at;
        while (e < n && z[e] == ' ') /* the blanks before a word belong to it */
            e++;
        for (at = i; e < n && z[e] != ' ';) {
            if (z[e] == '\x1b') { /* a colour takes no room */
                while (e < n && z[e] != 'm')
                    e++;
                e += e < n;
                continue;
            }
            cells += ((unsigned char)z[e] & 0xC0u) != 0x80u;
            e++;
        }
        while (at < n && z[at] == ' ')
            at++;
        if (col > 2u && col + (at - i) + cells > w && cells > 0) {
            buf_puts(out, "\n  ");
            col = 2;
            i = at;
        }
        buf_put(out, z + i, e - i);
        col += (at - i) + cells;
        i = e;
    }
}

void st_error(buf *out, const char *z)
{
    buf t;
    int n;
    buf_init(&t, out->limit);
    clean(&t, z);
    buf_putc(&t, '\0');
    n = t.err ? -1 : text_snprintf(NULL, 0, T(gui_terminal_error), t.p);
    if (n < 0)
        out->err = 1;
    else if (buf_reserve(out, (size_t)n + 1u) == 0) {
        (void)text_snprintf(out->p + out->len, (size_t)n + 1u, T(gui_terminal_error), t.p);
        out->len += (size_t)n;
    }
    buf_free(&t);
}

void st_line(buf *out, const sbxc_line *l, int colour)
{
    buf t;
    const char *on = "";
    if (l->text[0] == '\0' && l->kind != V2_SBX_R_ERROR)
        return;
    if (colour)
        on = l->kind == V2_SBX_R_ERROR ? RED : l->kind == V2_SBX_R_REPORT ? CYAN
             : l->kind == V2_SBX_R_NOTICE ? YELLOW : l->kind == V2_SBX_R_COMMAND ? FAINT : "";
    buf_puts(out, on);
    if (l->kind == V2_SBX_R_NOTICE)
        buf_puts(out, "* ");
    else if (l->kind == V2_SBX_R_COMMAND)
        buf_puts(out, "> ");
    buf_init(&t, out->limit);
    if (l->callsign[0] != '\0' && l->kind != V2_SBX_R_LINE) {
        size_t n = strlen(l->callsign);
        if (!begins(l->text, l->callsign, n)) {
            clean(&t, l->callsign);
            buf_puts(&t, ": ");
        }
    }
    clean(&t, l->text[0] != '\0' ? l->text : T(gui_terminal_refused));
    if (l->kind == V2_SBX_R_ERROR) {
        buf_putc(&t, '\0');
        st_error(out, t.err ? "" : t.p);
    } else
        buf_put(out, t.p, t.len);
    buf_free(&t);
    if (on[0] != '\0')
        buf_puts(out, PLAIN);
}

/* The airport where they work: "" is the session's first one. */
static const char *works_at(const v2_sbx_session *s, const char *at) { return at[0] != '\0' ? at : s->icao; }

void st_prompt(char *out, size_t cap, const v2_sbx_session *s, const char *at, const char *cs)
{
    char place[64];
    gm_str o;
    gm_str_init(&o, place, sizeof place);
    if (s == NULL)
        gm_str_puts(&o, T(gui_terminal_prompt_no_session));
    else if (works_at(s, at)[0] == '\0')
        gm_str_puts(&o, T(gui_terminal_prompt_no_airport));
    else
        gm_str_text(&o, works_at(s, at), strlen(works_at(s, at)));
    gm_str_init(&o, out, cap);
    if (s != NULL && s->paused)
        gm_str_fmt(&o, T(gui_terminal_prompt_paused), place);
    else
        gm_str_puts(&o, place);
    if (cs[0] != '\0') {
        gm_str_putc(&o, ' ');
        gm_str_text(&o, cs, strlen(cs));
    }
    gm_str_puts(&o, "> ");
}

void st_change(buf *out, const v2_sbx_aircraft *a)
{
    clean(out, a->callsign);
    buf_puts(out, ": ");
    clean(out, a->status[0] != '\0' ? a->status : T(gui_terminal_there));
    if (a->todo[0] != '\0') {
        buf_puts(out, ", ");
        clean(out, a->todo);
    }
}

/* z in exactly w columns. */
static void cell(buf *out, const char *z, int w, int right)
{
    buf t;
    size_t i, at = 0, n = 0;
    if (w <= 0)
        return;
    buf_init(&t, 1024);
    clean(&t, z);
    for (i = 0; i < t.len; i++)
        n += ((unsigned char)t.p[i] & 0xC0u) != 0x80u;
    for (i = n; right && i < (size_t)w; i++)
        buf_putc(out, ' ');
    if (n > (size_t)w) {
        for (i = 0; at < t.len; at++)
            if (((unsigned char)t.p[at] & 0xC0u) != 0x80u && i++ == (size_t)w - 1u)
                break;
        buf_put(out, t.p, at);
        buf_puts(out, "\xE2\x80\xA6"); /* an ellipsis */
    } else {
        buf_put(out, t.p, t.len);
        for (i = n; !right && i < (size_t)w; i++)
            buf_putc(out, ' ');
    }
    buf_free(&t);
}

static const char *num(char z[16], long long v, int digits)
{
    gm_str s;
    gm_str_init(&s, z, 16);
    if (digits > 0)
        gm_str_zpad(&s, (uint64_t)(v < 0 ? 0 : v), digits);
    else
        gm_str_i64(&s, v);
    return z;
}

static void clock_text(gm_str *s, uint32_t t)
{
    if (t >= 3600u) {
        gm_str_u64(s, t / 3600u);
        gm_str_putc(s, ':');
    }
    gm_str_zpad(s, t / 60u % 60u, t >= 3600u ? 2 : 1);
    gm_str_putc(s, ':');
    gm_str_zpad(s, t % 60u, 2);
}

/* What the list shows of each, from the left, and what goes first in a narrow window. */
enum { C_CALLSIGN = 0, C_TYPE, C_RULES, C_STATUS, C_TODO, C_ALT, C_SPEED, C_HEADING, C_CODE, C_COUNT };
static const struct {
    text_ref title;     /* NULL: none */
    int w, right, goes; /* w 0: what is left; goes: the higher the sooner, 0 never */
} cols[C_COUNT] = {{TR(gui_terminal_list_callsign), 10, 0, 0}, {TR(gui_terminal_list_type), 5, 0, 3}, {NULL, 3, 0, 4},
                   {TR(gui_terminal_list_status), 0, 0, 0}, {TR(gui_terminal_list_instruction), 0, 0, 0}, {TR(gui_terminal_list_feet), 5, 1, 0},
                   {TR(gui_terminal_list_knots), 4, 1, 1}, {TR(gui_terminal_list_heading), 4, 1, 2}, {TR(gui_terminal_list_code), 5, 1, 5}};

static const char *col_text(const v2_sbx_aircraft *a, int k, char z[16])
{
    switch (k) {
    case C_CALLSIGN: return a->callsign;
    case C_TYPE: return a->type;
    case C_RULES: return a->rules == 'I' ? "IFR" : "VFR";
    case C_STATUS: return a->status;
    case C_TODO: return a->todo;
    case C_ALT: return num(z, a->alt_ft, 0);
    case C_SPEED: return num(z, a->gs_kt, 0);
    case C_HEADING: return num(z, a->hdg, 3);
    default: return num(z, a->squawk, 4);
    }
}

void st_table(buf *out, const sct_list *l, const v2_sbx_session *s, const char *at, int width, int rows, int colour)
{
    int w = width > 40 ? width - 1 : 39, wide[C_COUNT], rest, y, k, goes;
    char z[400], v[16], t[16];
    size_t i, waits = 0;
    gm_str o;
    for (goes = 6; goes > 0; goes--) { /* without those that go sooner, until the status has room */
        rest = w;
        for (k = 0; k < C_COUNT; k++) {
            wide[k] = cols[k].goes < goes ? cols[k].w : 0;
            rest -= wide[k] > 0 ? wide[k] + 1 : 0;
        }
        if (rest >= 18)
            break;
    }
    wide[C_TODO] = rest > 36 ? rest * 2 / 5 : 0;
    wide[C_STATUS] = rest - (wide[C_TODO] > 0 ? wide[C_TODO] + 1 : 0);
    for (i = 0; i < l->n; i++)
        waits += sct_waits(&l->row[i].ac) == 2;
    gm_str_init(&o, z, sizeof z);
    if (s == NULL)
        gm_str_puts(&o, T(gui_terminal_list_no_session));
    else {
        gm_str_init(&o, t, sizeof t);
        clock_text(&o, s->elapsed_s);
        (void)text_snprintf(z, sizeof z, s->paused ? T(gui_terminal_list_head_paused) : T(gui_terminal_list_head),
                            works_at(s, at)[0] != '\0' ? works_at(s, at) : s->name, t, (int)l->n, (int)waits);
    }
    buf_puts(out, colour ? BOLD : "");
    cell(out, z, w, 0);
    buf_puts(out, colour ? PLAIN : "");
    for (y = 1; y < rows - 1; y++) {
        const v2_sbx_aircraft *a = NULL;
        const char *on = "";
        int first = 1;
        buf_puts(out, "\r\n");
        if (y >= 2 && (size_t)(y - 2) < l->n) {
            if (y == rows - 2 && l->n > (size_t)(y - 1)) { /* no place for all of them */
                int more = (int)(l->n - (size_t)(y - 2));
                (void)text_snprintf(z, sizeof z, TN(gui_terminal_list_more, more), more);
                cell(out, z, w, 0);
                continue;
            }
            a = &l->row[y - 2].ac;
        }
        if (y > 1 && a == NULL) {
            cell(out, y == 2 ? T(gui_terminal_list_empty) : "", w, 0);
            continue;
        }
        if (colour)
            on = y == 1 ? FAINT : sct_waits(a) == 2 ? YELLOW : "";
        buf_puts(out, on);
        for (k = 0; k < C_COUNT; k++) {
            if (wide[k] <= 0)
                continue;
            buf_puts(out, first ? "" : " ");
            first = 0;
            cell(out, a != NULL ? col_text(a, k, v) : cols[k].title != NULL ? text_get(text_lang_now, cols[k].title) : "", wide[k], cols[k].right);
        }
        buf_puts(out, on[0] != '\0' ? PLAIN : "");
    }
    buf_puts(out, "\r\n");
    buf_puts(out, colour ? FAINT : "");
    cell(out, T(gui_terminal_list_leave), w, 0);
    buf_puts(out, colour ? PLAIN : "");
}

/* ---- JSON --------------------------------------------------------------------------------- */

static void event(buf *b, const char *name)
{
    buf_puts(b, "{\"event\":");
    json_put_string(b, name);
}

static void str(buf *b, const char *key, const char *v)
{
    buf_puts(b, ",\"");
    buf_puts(b, key);
    buf_puts(b, "\":");
    json_put_string(b, v);
}

static void num_of(buf *b, const char *key, long long v)
{
    buf_puts(b, ",\"");
    buf_puts(b, key);
    buf_puts(b, "\":");
    buf_put_i64(b, v);
}

static void yes(buf *b, const char *key, int v)
{
    buf_puts(b, ",\"");
    buf_puts(b, key);
    buf_puts(b, v ? "\":true" : "\":false");
}

static void letter(buf *b, const char *key, uint8_t c)
{
    char z[2];
    z[0] = (char)c;
    z[1] = '\0';
    str(b, key, z);
}

static void where(buf *b, const char *source, unsigned line)
{
    if (source[0] == '\0')
        return;
    str(b, "source", source);
    num_of(b, "line", line);
}

void st_json_line(buf *b, const sbxc_line *l, const char *source, unsigned line)
{
    event(b, l->kind == 0                  ? "sent"
             : l->kind == V2_SBX_R_LINE    ? "reply"
             : l->kind == V2_SBX_R_OK      ? "done"
             : l->kind == V2_SBX_R_ERROR   ? "error"
             : l->kind == V2_SBX_R_REPORT  ? "report"
             : l->kind == V2_SBX_R_COMMAND ? "command" : "notice");
    if (l->cmd != 0)
        num_of(b, "id", l->cmd);
    if (l->callsign[0] != '\0')
        str(b, "aircraft", l->callsign);
    str(b, "text", l->text);
    where(b, source, line);
    buf_putc(b, '}');
}

void st_json_error(buf *b, const char *text, const char *source, unsigned line)
{
    event(b, "error");
    str(b, "text", text);
    where(b, source, line);
    buf_putc(b, '}');
}

void st_json_note(buf *b, const char *name, const char *text)
{
    event(b, name);
    str(b, "text", text);
    buf_putc(b, '}');
}

void st_json_aircraft(buf *b, const v2_sbx_aircraft *a)
{
    char filed[SBF_ROUTE];
    char sq[16];
    event(b, "aircraft");
    str(b, "aircraft", a->callsign);
    num_of(b, "session", (long long)a->session);
    str(b, "type", a->type);
    letter(b, "engine", a->engine);
    letter(b, "weight", a->weight);
    letter(b, "rules", a->rules);
    str(b, "departure", a->dep);
    str(b, "arrival", a->arr);
    num_of(b, "cruise_ft", a->cruise_ft);
    sbf_route(a, filed, sizeof filed);
    str(b, "route", filed);
    str(b, "remarks", a->remarks);
    str(b, "squawk", num(sq, a->squawk, 4));
    buf_puts(b, ",\"lat\":");
    buf_put_fixed(b, (double)a->lat_e7 / 1e7, 7);
    buf_puts(b, ",\"lon\":");
    buf_put_fixed(b, (double)a->lon_e7 / 1e7, 7);
    num_of(b, "altitude_ft", a->alt_ft);
    num_of(b, "vertical_fpm", a->vs_fpm);
    num_of(b, "speed_kt", a->gs_kt);
    num_of(b, "airspeed_kt", a->ias_kt);
    num_of(b, "heading", a->hdg);
    num_of(b, "track_true", a->track);
    yes(b, "on_ground", a->on_ground);
    str(b, "status", a->status);
    str(b, "instruction", a->todo);
    str(b, "clearance", a->clr);
    str(b, "runway", a->runway);
    str(b, "hold_short", a->hold_short);
    str(b, "on", a->on);
    yes(b, "waits", sct_waits(a) == 2);
    str(b, "behind", a->behind);
    buf_putc(b, '}');
}

void st_json_gone(buf *b, uint64_t session, const char *callsign)
{
    event(b, "gone");
    str(b, "aircraft", callsign);
    num_of(b, "session", (long long)session);
    buf_putc(b, '}');
}

static void session(buf *b, const v2_sbx_session *s, int still)
{
    char f[16];
    gm_str o;
    num_of(b, "id", s->id);
    str(b, "name", s->name);
    str(b, "icao", s->icao);
    str(b, "airport", s->airport);
    str(b, "owner", s->owner);
    yes(b, "paused", s->paused);
    yes(b, "mine", s->mine);
    num_of(b, "aircraft", s->aircraft);
    num_of(b, "arrivals", s->arrivals);
    num_of(b, "departures", s->departures);
    num_of(b, "to_come", s->waiting);
    gm_str_init(&o, f, sizeof f);
    if (s->freq_khz != 0)
        gm_fmt_freq(&o, s->freq_khz);
    str(b, "frequency", f);
    str(b, "operators", s->operators);
    str(b, "navdata", s->navdata);
    str(b, "cycle", s->nav_cycle);
    yes(b, "navdata_private", s->nav_private);
    str(b, "wind", s->wind);
    if (!still)
        num_of(b, "elapsed_s", s->elapsed_s);
}

void st_json_session(buf *b, const v2_sbx_session *s, int still)
{
    event(b, "session");
    if (s == NULL)
        num_of(b, "id", 0);
    else
        session(b, s, still);
    buf_putc(b, '}');
}

void st_json_sessions(buf *b, const sbxc_view *v)
{
    size_t i;
    event(b, "sessions");
    buf_puts(b, ",\"sessions\":[");
    for (i = 0; i < v->nsessions; i++) {
        const v2_sbx_session *s = &v->sessions[i];
        buf_puts(b, i > 0 ? ",{\"id\":" : "{\"id\":");
        buf_put_u64(b, s->id);
        str(b, "name", s->name);
        str(b, "icao", s->icao);
        str(b, "owner", s->owner);
        yes(b, "mine", s->mine);
        buf_putc(b, '}');
    }
    buf_puts(b, "]}");
}

void st_json_files(buf *b, const sbxc_view *v)
{
    size_t i;
    event(b, "files");
    buf_puts(b, ",\"files\":[");
    for (i = 0; i < v->nfiles; i++) {
        const v2_sbx_file *f = &v->files[i];
        buf_puts(b, i > 0 ? ",{\"kind\":" : "{\"kind\":");
        json_put_string(b, f->kind == V2_SBX_F_AIRPORT ? "airport" : f->kind == V2_SBX_F_SCENARIO ? "scenario"
                           : f->kind == V2_SBX_F_NAVDATA ? "navdata" : "saved");
        str(b, "name", f->name);
        str(b, "icao", f->icao);
        str(b, "owner", f->owner);
        yes(b, "mine", f->mine);
        num_of(b, "size", f->size);
        num_of(b, "aircraft", f->aircraft);
        num_of(b, "changed", (long long)f->changed);
        if (f->kind == V2_SBX_F_NAVDATA) {
            str(b, "cycle", f->cycle);
            str(b, "from", f->from);
            str(b, "to", f->to);
            str(b, "source", f->source);
            yes(b, "shared", f->shared);
            yes(b, "closed", f->closed);
        }
        buf_putc(b, '}');
    }
    buf_puts(b, "]}");
}
