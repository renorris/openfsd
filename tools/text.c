/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Build-time tool: the locale files (locale/, see its README) for the code.
 *
 *   text --lang en FILE... [--lang de FILE...]... [--pseudo] COMMAND...
 *
 *   --c DIR              DIR/langs.h, DIR/langs.c, and DIR/COMPONENT.h and .c for
 *                        each component (the first part of a section's name)
 *   --sh FILE            the texts of [ctl...] into FILE (install.sh), between its marks
 *   --sh-check FILE      fails when they are not those in FILE
 *   --cs COMPONENT[,COMPONENT...] FILE   a C# class with the texts of these components:
 *                        Openfsd.Adapters.Text for "adapters", which has the language too,
 *                        Openfsd.Text for others. Log lines are English in every language
 *   --json SECTION       a section as JSON, in English, on stdout
 *   --keys               every key, with its name in C, bash and C#
 *
 * The first language is English, which has every text; one that a translation
 * does not have comes out in English. --pseudo adds a made-up language, en-XA:
 * English with accents, longer, its arguments numbered. Text on a screen
 * without accents then is text that did not come from here.
 *
 * A comment line "# max 63" right above a text is the most bytes it may have in any
 * language, not counting its placeholders.
 *
 * It reads the part of TOML the files use: comments, [sections], bare keys,
 * "strings", """long strings""", and { one = "...", other = "..." }. Files are
 * written only when they change, so that make compiles only what has to be.
 * Runs on the build host, also when cross-compiling. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ZERO, ONE, TWO, FEW, MANY, OTHER, FORMS };
static const char *const form_names[FORMS] = {"zero", "one", "two", "few", "many", "other"};

#define MAX_LANGS 64
#define MAX_ARGS 12
#define MAX_TEXT 4095 /* the longest string literal C99 promises */
#define MAX_ENGLISH 2400 /* the longest English text: other languages need more letters, and the made-up one even more */

typedef struct {
    char *key;       /* "gui.launcher.sign_in" */
    size_t section;  /* the length of "gui.launcher" */
    const char *file;
    int line;
    int plural;      /* has forms; else f[OTHER] alone */
    char *f[FORMS];
    size_t max;      /* "# max N" above it: bytes it may have, placeholders not counted; 0: any */
} entry;

typedef struct {
    const char *tag;
    char *name, *plural;
    entry *e;
    size_t n, cap;
} language;

static language langs[MAX_LANGS];
static int nlangs, pseudo;
static int problems;

static void problem(const char *file, int line, const char *fmt, ...)
{
    va_list ap;
    if (file != NULL)
        fprintf(stderr, "%s:%d: ", file, line);
    else
        fprintf(stderr, "text: ");
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    problems++;
}

static void *need(void *p)
{
    if (p == NULL) {
        fprintf(stderr, "text: out of memory\n");
        exit(1);
    }
    return p;
}

/* ---- a growing string ---- */

typedef struct {
    char *p;
    size_t n, cap;
} str;

static void put(str *s, const char *p, size_t n)
{
    if (s->n + n + 1 > s->cap) {
        s->cap = (s->n + n + 1) * 2;
        s->p = need(realloc(s->p, s->cap));
    }
    memcpy(s->p + s->n, p, n);
    s->n += n;
    s->p[s->n] = '\0';
}
static void putz(str *s, const char *z) { put(s, z, strlen(z)); }
static void putch(str *s, char c) { put(s, &c, 1); }
static void putf(str *s, const char *fmt, ...)
{
    char b[512];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof b) {
        fprintf(stderr, "text: a name is too long\n");
        exit(1);
    }
    put(s, b, (size_t)n);
}

/* ---- the files ---- */

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    str s = {0};
    char b[65536];
    size_t n;
    if (f == NULL) {
        problem(NULL, 0, "cannot open %s", path);
        return NULL;
    }
    put(&s, "", 0);
    while ((n = fread(b, 1, sizeof b, f)) > 0)
        put(&s, b, n);
    fclose(f);
    return s.p;
}

typedef struct {
    const char *file, *p;
    int line;
} reader;

static void blanks(reader *r)
{
    while (*r->p == ' ' || *r->p == '\t')
        r->p++;
}
static void to_line_end(reader *r)
{
    blanks(r);
    if (*r->p == '#')
        r->p += strcspn(r->p, "\n");
    if (*r->p == '\r')
        r->p++;
    if (*r->p != '\n' && *r->p != '\0')
        problem(r->file, r->line, "unexpected: %.20s", r->p);
    r->p += strcspn(r->p, "\n");
}

static size_t word(const char *p)
{
    size_t n = 0;
    while ((p[n] >= 'a' && p[n] <= 'z') || (p[n] >= '0' && p[n] <= '9') || p[n] == '_')
        n++;
    return n;
}

static void put_utf8(str *s, unsigned long c)
{
    if (c < 0x80) {
        putch(s, (char)c);
    } else if (c < 0x800) {
        putch(s, (char)(0xc0 | c >> 6));
        putch(s, (char)(0x80 | (c & 0x3f)));
    } else {
        putch(s, (char)(0xe0 | c >> 12));
        putch(s, (char)(0x80 | (c >> 6 & 0x3f)));
        putch(s, (char)(0x80 | (c & 0x3f)));
    }
}

/* A "string" or """string""" at r. NULL: said what is wrong, and at the end of the line. */
static char *string(reader *r)
{
    str s = {0};
    int is_long = strncmp(r->p, "\"\"\"", 3) == 0, at = r->line;
    if (*r->p != '"') {
        problem(r->file, r->line, "a \"text\" is expected here");
        r->p += strcspn(r->p, "\n");
        return NULL;
    }
    put(&s, "", 0);
    r->p += is_long ? 3 : 1;
    if (is_long) { /* a line end right after the quotes does not count */
        if (*r->p == '\r')
            r->p++;
        if (*r->p == '\n') {
            r->p++;
            r->line++;
        }
    }
    for (;; r->p++) {
        char c = *r->p;
        if (c == '\0' || (c == '\n' && !is_long)) {
            problem(r->file, at, "the text has no closing quote");
            return NULL;
        }
        if (c == '"' && (!is_long || strncmp(r->p, "\"\"\"", 3) == 0))
            break;
        if (c == '\r' && r->p[1] == '\n')
            continue; /* a checkout with CR LF */
        if (c == '\n')
            r->line++;
        if (c != '\\') {
            putch(&s, c);
            continue;
        }
        c = *++r->p;
        switch (c) {
        case 'n': putch(&s, '\n'); break;
        case 't': putch(&s, '\t'); break;
        case '"':
        case '\\': putch(&s, c); break;
        case 'u': {
            char h[5] = {0}, *end;
            unsigned long v;
            memcpy(h, r->p + 1, strnlen(r->p + 1, 4));
            v = strtoul(h, &end, 16);
            if (end != h + 4 || v == 0) {
                problem(r->file, r->line, "\\u needs four hexadecimal digits");
                break;
            }
            put_utf8(&s, v);
            r->p += 4;
            break;
        }
        case '\r':
        case '\n':
            if (is_long) { /* joins the lines, without the blanks before the next word */
                while (*r->p == ' ' || *r->p == '\t' || *r->p == '\n' || *r->p == '\r') {
                    if (*r->p == '\n')
                        r->line++;
                    r->p++;
                }
                r->p--;
                break;
            }
            /* fall through */
        default: problem(r->file, r->line, "unknown escape \\%c", c); break;
        }
    }
    r->p += is_long ? 3 : 1;
    return s.p;
}

static int utf8_ok(const char *z)
{
    const unsigned char *p = (const unsigned char *)z;
    while (*p != 0) {
        int more = *p < 0x80 ? 0 : (*p & 0xe0) == 0xc0 && *p >= 0xc2 ? 1 : (*p & 0xf0) == 0xe0 ? 2 : (*p & 0xf8) == 0xf0 ? 3 : -1;
        if (more < 0)
            return 0;
        for (p++; more > 0; more--, p++)
            if ((*p & 0xc0) != 0x80)
                return 0;
    }
    return 1;
}

static entry *find(language *l, const char *key)
{
    size_t i;
    for (i = 0; i < l->n; i++)
        if (strcmp(l->e[i].key, key) == 0)
            return &l->e[i];
    return NULL;
}

/* Sorted by key, for find_sorted: the files have thousands of texts. */
static language *sort_of;
static int by_key(const void *a, const void *b)
{
    return strcmp(sort_of->e[*(const size_t *)a].key, sort_of->e[*(const size_t *)b].key);
}

static void check_text(const entry *e, const char *t)
{
    size_t n = strlen(t);
    if (n == 0)
        problem(e->file, e->line, "%s is empty", e->key);
    else if (n > MAX_TEXT)
        problem(e->file, e->line, "%s is longer than %d bytes: make it several texts", e->key, MAX_TEXT);
    else if (strchr(" \n\t", t[0]) != NULL || strchr(" \n\t", t[n - 1]) != NULL)
        problem(e->file, e->line, "%s begins or ends with a blank: is it a part of a sentence? Texts are whole", e->key);
    if (!utf8_ok(t))
        problem(e->file, e->line, "%s is not UTF-8", e->key);
}

static void add(language *l, reader *r, const char *section, const char *name, size_t nlen, size_t max)
{
    entry *e;
    str k = {0};
    if (l->n == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 1024;
        l->e = need(realloc(l->e, l->cap * sizeof *l->e));
    }
    e = &l->e[l->n];
    memset(e, 0, sizeof *e);
    putz(&k, section);
    e->section = k.n;
    putch(&k, '.');
    put(&k, name, nlen);
    e->key = k.p;
    e->file = r->file;
    e->line = r->line;
    e->max = max;
    if (*r->p == '{') {
        e->plural = 1;
        r->p++;
        for (;;) {
            size_t n;
            int f;
            blanks(r);
            n = word(r->p);
            for (f = 0; f < FORMS; f++)
                if (strlen(form_names[f]) == n && strncmp(r->p, form_names[f], n) == 0)
                    break;
            r->p += n;
            blanks(r);
            if (f == FORMS || *r->p != '=' || e->f[f] != NULL) {
                problem(r->file, r->line, "%s: { one = \"...\", other = \"...\" } is expected", e->key);
                r->p += strcspn(r->p, "\n");
                return;
            }
            r->p++;
            blanks(r);
            if ((e->f[f] = string(r)) == NULL)
                return;
            check_text(e, e->f[f]);
            blanks(r);
            if (*r->p == ',') {
                r->p++;
                continue;
            }
            if (*r->p != '}')
                problem(r->file, r->line, "%s: } is missing", e->key);
            else
                r->p++;
            break;
        }
        if (e->f[OTHER] == NULL) {
            problem(r->file, e->line, "%s has no form \"other\"", e->key);
            return;
        }
    } else {
        if ((e->f[OTHER] = string(r)) == NULL)
            return;
        check_text(e, e->f[OTHER]);
    }
    l->n++;
}

/* TOML has every [section] once in a file, and programs for translators refuse a file that does not. */
static void once(const language *l, const char *path, int line, const char *section)
{
    static struct { const language *l; const char *path; int line; char name[128]; } *had;
    static size_t n, cap;
    size_t i;
    for (i = 0; i < n; i++)
        if (had[i].l == l && strcmp(had[i].path, path) == 0 && strcmp(had[i].name, section) == 0) {
            problem(path, line, "[%s] is also at line %d", section, had[i].line);
            return;
        }
    if (n == cap) {
        cap = cap ? cap * 2 : 256;
        had = need(realloc(had, cap * sizeof *had));
    }
    had[n].l = l;
    had[n].path = path;
    had[n].line = line;
    memcpy(had[n++].name, section, strlen(section) + 1);
}

static void load(language *l, const char *path)
{
    char *all = read_file(path);
    char section[128] = "";
    size_t max = 0;
    reader r;
    if (all == NULL)
        return;
    r.file = path;
    r.p = all;
    r.line = 1;
    if (strncmp(r.p, "\xef\xbb\xbf", 3) == 0)
        r.p += 3;
    for (; *r.p != '\0'; r.line++) {
        blanks(&r);
        if (*r.p == '[') {
            size_t n = strcspn(++r.p, "]\n"), i;
            if (r.p[n] != ']' || n == 0 || n >= sizeof section) {
                problem(path, r.line, "[section] is expected");
                r.p += strcspn(r.p, "\n");
            } else {
                for (i = 0; i < n; i++)
                    if (word(r.p + i) == 0 && (r.p[i] != '.' || i == 0 || r.p[i - 1] == '.' || i + 1 == n))
                        problem(path, r.line, "a section's name has a-z, 0-9, _ and dots");
                memcpy(section, r.p, n);
                section[n] = '\0';
                once(l, path, r.line, section);
                r.p += n + 1;
                to_line_end(&r);
            }
        } else if (*r.p != '#' && *r.p != '\n' && *r.p != '\r' && *r.p != '\0') {
            size_t n = word(r.p);
            const char *name = r.p;
            r.p += n;
            blanks(&r);
            if (n == 0 || *r.p != '=' || section[0] == '\0') {
                problem(path, r.line, "key = \"text\" is expected, below a [section]");
                r.p += strcspn(r.p, "\n");
            } else {
                r.p++;
                blanks(&r);
                if (strcmp(section, "language") == 0) {
                    char *v = string(&r);
                    if (n == 4 && strncmp(name, "name", 4) == 0)
                        l->name = v;
                    else if (n == 6 && strncmp(name, "plural", 6) == 0)
                        l->plural = v;
                    else
                        problem(path, r.line, "[language] has name and plural");
                } else {
                    add(l, &r, section, name, n, max);
                    max = 0;
                }
                to_line_end(&r);
            }
        } else {
            if (strncmp(r.p, "# max ", 6) == 0)
                max = strtoul(r.p + 6, NULL, 10);
            r.p += strcspn(r.p, "\n");
        }
        if (*r.p == '\0')
            break;
        r.p++;
    }
    /* (the texts are copies, the file names the command line's) */
    free(all);
}

/* ---- placeholders ---- */

/* "{callsign}", "{count:d}", "{size:.1f}": a name, and a printf conversion when it is not s. */
typedef struct {
    char name[40], spec[16];
    int at;    /* the first argument it takes, from 1 */
    int takes; /* how many: 2 with a precision of * */
} hole;

static int spec_ok(const char *z)
{
    const char *p = z;
    int longs = 0;
    p += strspn(p, "-+ #0");
    p += strspn(p, "0123456789");
    if (*p == '.') {
        p++;
        p += *p == '*' ? 1 : (int)strspn(p, "0123456789");
    }
    while (*p == 'l' && longs++ < 2)
        p++;
    return *p != '\0' && strchr(longs ? "dixXu" : "dixXucsf", *p) != NULL && p[1] == '\0';
}

/* The next piece of a text at *p: a hole (1), or a character of it (0), {{ and }} being one. -1 at the end. */
static int next(const entry *e, const char **p, hole *h)
{
    const char *z = *p;
    size_t n, s;
    if (*z == '\0')
        return -1;
    if ((*z == '{' || *z == '}') && z[1] == *z) {
        *p = z + 2;
        h->name[0] = *z;
        return 0;
    }
    if (*z != '{') {
        if (*z == '}')
            problem(e->file, e->line, "%s: a } alone (a brace is written twice)", e->key);
        h->name[0] = *z;
        *p = z + 1;
        return 0;
    }
    n = word(z + 1);
    s = z[1 + n] == ':' ? strcspn(z + n + 2, "}") : 0;
    memset(h, 0, sizeof *h);
    if (n == 0 || n >= sizeof h->name || s >= sizeof h->spec - 1 || (z[1 + n] != '}' && z[1 + n] != ':')) {
        problem(e->file, e->line, "%s: {name} or {name:d} is expected (a brace is written twice)", e->key);
        *p = z + strlen(z);
        return -1;
    }
    memcpy(h->name, z + 1, n);
    if (z[1 + n] == ':')
        memcpy(h->spec, z + n + 2, s);
    else
        strcpy(h->spec, "s");
    if (!spec_ok(h->spec))
        problem(e->file, e->line, "%s: {%s:%s}: not a conversion this knows (d u ld lld x .1f c .*s ...)", e->key, h->name, h->spec);
    h->takes = strchr(h->spec, '*') != NULL ? 2 : 1;
    *p = z + n + 2 + (z[1 + n] == ':' ? s + 1 : 0);
    return 1;
}

static int holes(const entry *e, const char *t, hole out[MAX_ARGS])
{
    int n = 0, at = 1, k;
    hole h;
    while ((k = next(e, &t, &h)) >= 0) {
        if (k == 0)
            continue;
        if (n == MAX_ARGS) {
            problem(e->file, e->line, "%s has more than %d placeholders", e->key, MAX_ARGS);
            break;
        }
        h.at = at;
        at += h.takes;
        out[n++] = h;
    }
    return n;
}

/* Which of the English text's holes (en, n) each hole of t is: the k-th {name} is the k-th there, or the last. */
static int match(const hole *own, int i, const hole *en, int n)
{
    int k, nth = 0, found = -1;
    for (k = 0; k < i; k++)
        nth += strcmp(own[k].name, own[i].name) == 0;
    for (k = 0; k < n; k++)
        if (strcmp(en[k].name, own[i].name) == 0) {
            found = k;
            if (nth-- == 0)
                break;
        }
    return found;
}

/* The bytes of a text without its placeholders, against "# max N" of the English one. */
static void check_max(const entry *e, const char *t, const entry *en)
{
    size_t n = 0;
    int k;
    hole h;
    while ((k = next(e, &t, &h)) >= 0)
        n += k == 0;
    if (en->max > 0 && n > en->max)
        problem(e->file, e->line, "%s has %lu bytes; it may have %lu (%s:%d)", e->key, (unsigned long)n, (unsigned long)en->max,
                en->file, en->line);
}

/* Checks a text against the English one it stands for. 1: its arguments come in another order. */
static int against(const entry *e, const char *t, const entry *en, const char *ent)
{
    hole a[MAX_ARGS], b[MAX_ARGS];
    int na = holes(e, t, a), nb = holes(en, ent, b), i, k, seen[MAX_ARGS] = {0}, other = na != nb;
    for (i = 0; i < na; i++) {
        k = match(a, i, b, nb);
        if (k < 0) {
            problem(e->file, e->line, "%s: {%s} is not in the English text", e->key, a[i].name);
            continue;
        }
        if (strcmp(a[i].spec, b[k].spec) != 0)
            problem(e->file, e->line, "%s: {%s:%s} is {%s:%s} in the English text", e->key, a[i].name, a[i].spec, b[k].name, b[k].spec);
        seen[k] = 1;
        other |= k != i;
    }
    for (k = 0; k < nb; k++)
        if (!seen[k])
            problem(e->file, e->line, "%s: {%s} of the English text is missing", e->key, b[k].name);
    return other;
}

/* ---- texts for each language of code ---- */

typedef enum { AS_PRINTF, AS_PRINTF_PSEUDO, AS_NUMBERED, AS_PSEUDO, AS_RAW, AS_RAW_PSEUDO } form_of;

static const char *accent(char c)
{
    static const char from[] = "aeiouycnAEIOUCNdgkst";
    static const char *const to[] = {"á", "é", "í", "ó", "ú", "ý", "ç", "ñ", "Á", "É", "Í", "Ó", "Ú", "Ç", "Ñ"};
    const char *p = c != '\0' ? strchr(from, c) : NULL;
    return p != NULL && (size_t)(p - from) < sizeof to / sizeof to[0] ? to[p - from] : NULL;
}

/* A text as printf wants it (or as it is: RAW). Without a placeholder, a % stays one: such a text is no format. */
static char *convert(const entry *e, const char *t, const entry *en, const char *ent, form_of how)
{
    hole own[MAX_ARGS], b[MAX_ARGS], h;
    int n = holes(e, t, own), nb = holes(en, ent, b), i = 0, k;
    int fake = how == AS_PSEUDO || how == AS_RAW_PSEUDO || how == AS_PRINTF_PSEUDO, raw = how == AS_RAW || how == AS_RAW_PSEUDO;
    const char *p = t;
    size_t letters = 0;
    str s = {0};
    put(&s, "", 0);
    if (fake)
        putch(&s, '[');
    while ((k = next(e, &p, &h)) >= 0) {
        if (k == 0) {
            const char *acc = fake ? accent(h.name[0]) : NULL;
            letters++;
            if (acc != NULL)
                putz(&s, acc);
            else
                putch(&s, h.name[0]);
            if (h.name[0] == '%' && n > 0 && !raw)
                putch(&s, '%');
            continue;
        }
        if (raw) {
            putf(&s, "{%s}", h.name);
        } else if (how == AS_PRINTF || how == AS_PRINTF_PSEUDO) {
            putf(&s, "%%%s", h.spec);
        } else {
            int m = match(own, i, b, nb);
            const char *star = strchr(h.spec, '*');
            if (m < 0)
                break; /* (against has said so) */
            if (star != NULL)
                putf(&s, "%%%d$%.*s*%d$%s", b[m].at + 1, (int)(star - h.spec), h.spec, b[m].at, star + 1);
            else
                putf(&s, "%%%d$%s", b[m].at, h.spec);
        }
        i++;
    }
    if (fake) { /* a third longer, as other languages are */
        for (letters /= 3; letters > 0; letters--)
            putch(&s, letters % 6 == 0 ? ' ' : '~');
        putch(&s, ']');
    }
    return s.p;
}

static int is_log(const entry *e)
{
    const char *p = strstr(e->key, ".log");
    return p != NULL && (size_t)(p - e->key) < e->section && (p[4] == '.' || p[4] == '\0');
}

/* The text of e (English) in language l (nlangs: the made-up one), as code needs it. */
static char *text_in(entry *e, int l, int form, int raw)
{
    const char *en = e->f[form] != NULL ? e->f[form] : e->f[OTHER];
    entry *tr;
    if (l == nlangs)
        return convert(e, en, e, en, raw ? AS_RAW_PSEUDO : AS_PSEUDO);
    tr = l > 0 ? find(&langs[l], e->key) : NULL;
    if (tr != NULL) {
        const char *t = tr->f[form] != NULL ? tr->f[form] : tr->f[OTHER];
        return convert(tr, t, e, en, raw ? AS_RAW : against(tr, t, e, en) ? AS_NUMBERED : AS_PRINTF);
    }
    return convert(e, en, e, en, raw ? AS_RAW : AS_PRINTF);
}

static int all_langs(void) { return nlangs + pseudo; }
static const char *tag_of(int l) { return l == nlangs ? "en-XA" : langs[l].tag; }

static void write_if_changed(const char *path, str *s)
{
    FILE *f = fopen(path, "rb");
    if (f != NULL) {
        char *old;
        int same;
        fclose(f);
        old = read_file(path);
        same = old != NULL && strcmp(old, s->p) == 0;
        free(old);
        if (same)
            return;
    }
    f = fopen(path, "wb");
    if (f == NULL || fwrite(s->p, 1, s->n, f) != s->n || fclose(f) != 0) {
        fprintf(stderr, "text: cannot write %s\n", path);
        exit(1);
    }
}

static void put_c(str *s, const char *t)
{
    putch(s, '"');
    for (; *t != '\0'; t++) {
        if (*t == '"' || *t == '\\') {
            putch(s, '\\');
            putch(s, *t);
        } else if (*t == '\n') {
            putz(s, "\\n");
        } else if (*t == '?') {
            putz(s, "\\?"); /* no trigraphs */
        } else if ((unsigned char)*t < 0x20 || (unsigned char)*t >= 0x7f) {
            putf(s, "\\%03o", (unsigned)(unsigned char)*t);
        } else {
            putch(s, *t);
        }
    }
    putch(s, '"');
}

/* gui.launcher.sign_in: gui_launcher_sign_in */
static const char *c_name(const char *key)
{
    static char b[4][200];
    static int turn;
    char *o = b[turn = (turn + 1) % 4];
    size_t i;
    for (i = 0; key[i] != '\0' && i + 1 < sizeof b[0]; i++)
        o[i] = key[i] == '.' ? '_' : key[i];
    o[i] = '\0';
    return o;
}

#define MADE "/* Generated by tools/text.c from locale/. Do not edit. */\n"

static void write_c(const char *dir)
{
    language *en = &langs[0];
    char path[1024];
    str h = {0}, c = {0};
    size_t i, j;
    int l, f;
    putf(&h, MADE "#ifndef OPENFSD_TEXT_LANGS_H\n#define OPENFSD_TEXT_LANGS_H\n#define TEXT_LANGS %d\n#endif\n", all_langs());
    snprintf(path, sizeof path, "%s/langs.h", dir);
    write_if_changed(path, &h);
    putz(&c, MADE "#include \"core/text.h\"\n\nconst text_lang_info text_langs[TEXT_LANGS] = {\n");
    for (l = 0; l < all_langs(); l++) {
        putf(&c, "    {\"%s\", ", tag_of(l));
        put_c(&c, l == nlangs ? "[Pseudo]" : langs[l].name);
        putf(&c, ", text_form_%s},\n", l == nlangs ? langs[0].plural : langs[l].plural);
    }
    putz(&c, "};\n");
    snprintf(path, sizeof path, "%s/langs.c", dir);
    write_if_changed(path, &c);
    for (i = 0; i < en->n; i++) {
        size_t clen = strcspn(en->e[i].key, ".");
        char comp[64], up[64];
        for (j = 0; j < i; j++) /* the component's first text writes all of it */
            if (strncmp(en->e[j].key, en->e[i].key, clen + 1) == 0)
                break;
        if (j < i)
            continue;
        if (clen >= sizeof comp)
            exit(1);
        memcpy(comp, en->e[i].key, clen);
        comp[clen] = '\0';
        for (j = 0; j <= clen; j++)
            up[j] = (char)(comp[j] >= 'a' && comp[j] <= 'z' ? comp[j] - 32 : comp[j]);
        h.n = c.n = 0;
        putf(&h, MADE "#ifndef OPENFSD_TEXT_%s_H\n#define OPENFSD_TEXT_%s_H\n#include \"core/text.h\"\n", up, up);
        putf(&c, MADE "#include \"text/%s.h\"\n", comp);
        for (j = i; j < en->n; j++) {
            entry *e = &en->e[j];
            const char *name = c_name(e->key);
            if (strncmp(e->key, comp, clen) != 0 || e->key[clen] != '.')
                continue;
            for (f = 0; f < FORMS; f++) {
                if (e->f[f] == NULL)
                    continue;
                putf(&h, "#define TXE_%s%s%s ", name, e->plural ? "_" : "", e->plural ? form_names[f] : "");
                put_c(&h, text_in(e, 0, f, 0));
                putch(&h, '\n');
            }
            if (is_log(e))
                continue;
            putf(&h, "extern const %s tx_%s[TEXT_LANGS];\n", e->plural ? "text_forms" : "char *const", name);
            putf(&c, "const %s tx_%s[TEXT_LANGS] = {\n", e->plural ? "text_forms" : "char *const", name);
            for (l = 0; l < all_langs(); l++) {
                putz(&c, e->plural ? "    {{" : "    ");
                for (f = e->plural ? 0 : OTHER; f < FORMS; f++) {
                    put_c(&c, text_in(e, l, f, 0));
                    putz(&c, f < OTHER ? ", " : "");
                }
                putz(&c, e->plural ? "}},\n" : ",\n");
            }
            putz(&c, "};\n");
        }
        /* a section named "live" goes to a script as it is, by name */
        for (j = i, f = 0; j < en->n; j++) {
            entry *e = &en->e[j];
            const char *k = e->key + clen + 1;
            int g;
            if (strncmp(e->key, comp, clen) != 0 || e->key[clen] != '.' || strncmp(k, "live.", 5) != 0)
                continue;
            if (f++ == 0) {
                putf(&h, "typedef struct {\n    const char *name;\n    const char *text[TEXT_LANGS];\n} tx_%s_live_text;\n", comp);
                putf(&c, "const tx_%s_live_text tx_%s_live[] = {\n", comp, comp);
            }
            for (g = e->plural ? 0 : OTHER; g < FORMS; g++) {
                if (e->plural && g != OTHER && all_langs() == 1 && e->f[g] == NULL)
                    continue;
                putf(&c, "    {\"%s%s%s\", {", k + 5, e->plural ? "." : "", e->plural ? form_names[g] : "");
                for (l = 0; l < all_langs(); l++) {
                    put_c(&c, text_in(e, l, g, 1));
                    putz(&c, l + 1 < all_langs() ? ", " : "");
                }
                putz(&c, "}},\n");
            }
        }
        if (f > 0) {
            putz(&c, "    {0},\n};\n");
            putf(&h, "extern const tx_%s_live_text tx_%s_live[]; /* ends with a NULL name */\n", comp, comp);
        }
        putz(&h, "#endif\n");
        snprintf(path, sizeof path, "%s/%s.h", dir, comp);
        write_if_changed(path, &h);
        snprintf(path, sizeof path, "%s/%s.c", dir, comp);
        write_if_changed(path, &c);
    }
}

/* ---- bash ---- */

#define SH_BEGIN "# BEGIN TEXTS (made by `make text` from locale/: do not edit here)\n"
#define SH_END "# END TEXTS\n"

static void put_sh(str *s, const char *t)
{
    putch(s, '\'');
    for (; *t != '\0'; t++)
        if (*t == '\'')
            putz(s, "'\\''");
        else
            putch(s, *t);
    putch(s, '\'');
}

/* ctl.users.title: T_users_title */
static const char *sh_name(const char *key) { return c_name(key + strlen("ctl.")); }

/* bash's printf knows no "%2$s": T_x_o has the order of the arguments when it is another one. */
static void put_sh_text(str *s, entry *e, int l, int f)
{
    entry *tr = l > 0 && l < nlangs ? find(&langs[l], e->key) : NULL;
    const char *en = e->f[f] != NULL ? e->f[f] : e->f[OTHER], *t = tr == NULL ? en : tr->f[f] != NULL ? tr->f[f] : tr->f[OTHER];
    char name[256];
    hole a[MAX_ARGS], b[MAX_ARGS];
    int na, nb, i;
    if (l > 0 && l < nlangs && tr == NULL)
        return; /* the English one is there */
    snprintf(name, sizeof name, "T_%s%s%s", sh_name(e->key), e->plural ? "_" : "", e->plural ? form_names[f] : "");
    putf(s, "    %s=", name);
    if (l == nlangs) { /* (convert numbers the arguments of this language: not for bash) */
        put_sh(s, convert(e, en, e, en, AS_PRINTF_PSEUDO));
        putch(s, '\n');
        return;
    }
    put_sh(s, convert(tr != NULL ? tr : e, t, e, en, AS_PRINTF));
    putch(s, '\n');
    if (tr != NULL && against(tr, t, e, en)) {
        na = holes(tr, t, a);
        nb = holes(e, en, b);
        putf(s, "    %s_o='", name);
        for (i = 0; i < na; i++)
            putf(s, "%s%d", i ? " " : "", b[match(a, i, b, nb)].at);
        putz(s, "'\n");
    }
}

static void write_sh(const char *path, int check)
{
    language *en = &langs[0];
    char *old = read_file(path), *b, *e;
    str s = {0};
    size_t i;
    int l, f;
    if (old == NULL)
        return;
    b = strstr(old, SH_BEGIN);
    e = b != NULL ? strstr(b, SH_END) : NULL;
    if (e == NULL) {
        problem(NULL, 0, "%s has no lines for its texts:\n%s%s", path, SH_BEGIN, SH_END);
        return;
    }
    put(&s, old, (size_t)(b - old));
    putz(&s, SH_BEGIN "texts_list() { TEXT_LANGS='");
    for (l = 0; l < all_langs(); l++)
        putf(&s, "%s%s", l ? " " : "", tag_of(l));
    putz(&s, "' TEXT_NAMES=(");
    for (l = 0; l < all_langs(); l++) {
        if (l > 0)
            putch(&s, ' ');
        put_sh(&s, l == nlangs ? "[Pseudo]" : langs[l].name);
    }
    putz(&s, "); }\n");
    for (l = 0; l < all_langs(); l++) {
        char fn[64];
        snprintf(fn, sizeof fn, "%s", tag_of(l));
        for (i = 0; fn[i] != '\0'; i++)
            fn[i] = (char)(fn[i] == '-' ? '_' : fn[i]);
        /* Called by a name made at run time, its variables used in other functions. */
        putf(&s, "# shellcheck disable=SC2034,SC2317\ntexts_%s() {\n    TEXT_NAME=", fn);
        put_sh(&s, l == nlangs ? "[Pseudo]" : langs[l].name);
        putf(&s, " TEXT_PLURAL=%s\n", l == nlangs ? en->plural : langs[l].plural);
        for (i = 0; i < en->n; i++)
            if (strncmp(en->e[i].key, "ctl.", 4) == 0)
                for (f = 0; f < FORMS; f++)
                    if (en->e[i].f[f] != NULL || (l > 0 && l < nlangs && en->e[i].plural))
                        put_sh_text(&s, &en->e[i], l, f);
        putz(&s, "}\n");
    }
    putz(&s, e);
    if (!check)
        write_if_changed(path, &s);
    else if (strcmp(old, s.p) != 0)
        problem(NULL, 0, "the texts in %s are not those of locale/: run `make text`", path);
    free(old);
}

/* ---- C# ---- */

/* vpilot.account.sign_in: AccountSignIn */
static const char *cs_name(const char *key)
{
    static char b[200];
    size_t n = 0;
    int up = 1;
    for (key += strcspn(key, ".") + 1; *key != '\0' && n + 1 < sizeof b; key++) {
        if (*key == '.' || *key == '_') {
            up = 1;
            continue;
        }
        b[n++] = (char)(up && *key >= 'a' && *key <= 'z' ? *key - 32 : *key);
        up = 0;
    }
    b[n] = '\0';
    return b;
}

static void put_cs(str *s, const char *t)
{
    const unsigned char *p = (const unsigned char *)t;
    putch(s, '"');
    for (; *p != 0; p++) {
        unsigned long c = *p;
        int more = c < 0x80 ? 0 : c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        if (c == '"' || c == '\\') {
            putch(s, '\\');
            putch(s, (char)c);
        } else if (c == '\n') {
            putz(s, "\\n");
        } else if (more == 0) {
            putch(s, (char)c);
        } else {
            c &= more == 1 ? 0x1f : more == 2 ? 0x0f : 0x07;
            for (; more > 0; more--)
                c = c << 6 | (*++p & 0x3f);
            putf(s, c > 0xffff ? "\\U%08lx" : "\\u%04lx", c);
        }
    }
    putch(s, '"');
}

/* {name:.200s}: the 200, and 0 for any other conversion. */
static int cut_at(const char *spec)
{
    size_t z = strlen(spec);
    return spec[0] == '.' && z > 2 && spec[z - 1] == 's' && strspn(spec + 1, "0123456789") == z - 2 ? atoi(spec + 1) : 0;
}

/* What string.Format wants: {0}, {1:F1}. The arguments are those of the English text (its form "other"), in its order. */
static char *cs_format(entry *e, int l, int f, const char *names[MAX_ARGS], const char *types[MAX_ARGS], int cuts[MAX_ARGS], int *nargs)
{
    static hole en[MAX_ARGS];
    entry *tr = l > 0 && l < nlangs && !is_log(e) ? find(&langs[l], e->key) : NULL;
    const char *ent = e->f[f] != NULL ? e->f[f] : e->f[OTHER], *p = tr == NULL ? ent : tr->f[f] != NULL ? tr->f[f] : tr->f[OTHER];
    int nb = holes(e, e->f[OTHER], en), i, k, fake = l == nlangs && !is_log(e);
    hole h;
    str s = {0};
    size_t letters = 0;
    *nargs = 0;
    for (i = 0; i < nb; i++) {
        size_t z = strlen(en[i].spec);
        char last = en[i].spec[z - 1];
        for (k = 0; k < *nargs && strcmp(names[k], en[i].name) != 0; k++)
            ;
        if (k < *nargs)
            continue;
        cuts[*nargs] = cut_at(en[i].spec);
        names[*nargs] = en[i].name; /* an int and a uint go into a long as they are */
        types[(*nargs)++] = last == 's' ? "string" : last == 'c' ? "char" : last == 'f' ? "double" :
                            last != 'x' && last != 'X' ? "long" : z > 1 && en[i].spec[z - 2] == 'l' ? "ulong" : "uint";
    }
    put(&s, "", 0);
    if (fake)
        putch(&s, '[');
    while ((k = next(tr != NULL ? tr : e, &p, &h)) >= 0) {
        if (k == 0) {
            const char *acc = fake ? accent(h.name[0]) : NULL;
            letters++;
            if (acc != NULL)
                putz(&s, acc);
            else
                putch(&s, h.name[0]);
            if ((nb > 0 || e->plural) && (h.name[0] == '{' || h.name[0] == '}'))
                putch(&s, h.name[0]);
            continue;
        }
        for (i = 0; i < *nargs && strcmp(names[i], h.name) != 0; i++)
            ;
        if (i == *nargs)
            problem(e->file, e->line, "%s: {%s} is not in the English text's form \"other\"", e->key, h.name);
        else if (strcmp(h.spec, "s") == 0 || strcmp(h.spec, "d") == 0 || strcmp(h.spec, "u") == 0 || strcmp(h.spec, "c") == 0 ||
                 strcmp(h.spec, "ld") == 0 || strcmp(h.spec, "lu") == 0 || strcmp(h.spec, "lld") == 0 || strcmp(h.spec, "llu") == 0)
            putf(&s, "{%d}", i);
        else if (h.spec[0] == '.' && h.spec[2] == 'f' && h.spec[3] == '\0')
            putf(&s, "{%d:F%c}", i, h.spec[1]);
        else if (h.spec[0] == '0' && h.spec[2] == 'd' && h.spec[3] == '\0')
            putf(&s, "{%d:D%c}", i, h.spec[1]);
        else if (strcmp(h.spec, "x") == 0)
            putf(&s, "{%d:x}", i);
        else if (cut_at(h.spec) > 0)
            putf(&s, "{%d}", i); /* the method cuts it */
        else
            problem(e->file, e->line, "%s: {%s:%s} has no form in C# yet (tools/text.c, cs_format)", e->key, h.name, h.spec);
    }
    if (fake) {
        for (letters /= 3; letters > 0; letters--)
            putch(&s, letters % 6 == 0 ? ' ' : '~');
        putch(&s, ']');
    }
    return s.p;
}

static int in_list(const char *key, const char *list)
{
    size_t n = strcspn(key, ".");
    while (*list != '\0') {
        size_t m = strcspn(list, ",");
        if (m == n && strncmp(key, list, n) == 0)
            return 1;
        list += m + (list[m] == ',');
    }
    return 0;
}

/* The language is a setting of the class for "adapters", which is in the library that a client's adapter and the launcher
 * share; the class of a client's own texts reads it there. */
static const char cs_shared[] =
    "        /// <summary>The language of the program (of this AppDomain): an index of Tags.</summary>\n"
    "        public static volatile int Language;\n"
    "        /// <summary>The language offered for a wanted tag, as text_lang_find does it (src/core/text.h): \"de-AT\"\n"
    "        /// finds \"de\", \"pt\" finds \"pt-BR\". English when there is none.</summary>\n"
    "        public static int Find(string tag)\n        {\n"
    "            string whole = (tag ?? \"\").Replace('_', '-');\n"
    "            for (string t = whole; t.Length > 0; t = t.Substring(0, Math.Max(0, t.LastIndexOf('-'))))\n"
    "                for (int i = 0; i < Tags.Length; i++)\n"
    "                    if (string.Equals(Tags[i], t, StringComparison.OrdinalIgnoreCase)) return i;\n"
    "            string first = whole.Split('-')[0];\n"
    "            for (int i = 0; first.Length > 0 && i < Tags.Length; i++)\n"
    "                if (string.Equals(Tags[i].Split('-')[0], first, StringComparison.OrdinalIgnoreCase)) return i;\n"
    "            return 0;\n        }\n"
    "        /// <summary>This one from now on: a tag, null for English.</summary>\n"
    "        public static void Use(string tag) { Language = Find(tag); }\n"
    "        [ThreadStatic] private static bool english;\n"
    "        /// <summary>What this makes, in English: for somebody else, whose language is not known.</summary>\n"
    "        public static string InEnglish(Func<string> text)\n        {\n"
    "            bool before = english;\n            english = true;\n"
    "            try { return text(); }\n            finally { english = before; }\n        }\n"
    "        /// <summary>The language of the text that this thread makes now.</summary>\n"
    "        public static int Now => english ? 0 : Language;\n";

static void write_cs(const char *list, const char *path)
{
    language *en = &langs[0];
    str s = {0};
    size_t i;
    int l, f, shared = in_list("adapters.", list);
    putf(&s, "// <auto-generated>Made by tools/text.c from locale/. Do not edit.</auto-generated>\n"
             "using System;\nusing System.Globalization;\n\nnamespace Openfsd%s\n{\n"
             "    /// <summary>The words people read (locale/README.md). Safe on any thread.</summary>\n"
             "    %s static class Text\n    {\n", shared ? ".Adapters" : "", shared ? "public" : "internal");
    putz(&s, "        public static readonly string[] Tags = { ");
    for (l = 0; l < all_langs(); l++)
        putf(&s, "%s\"%s\"", l ? ", " : "", tag_of(l));
    putz(&s, " };\n");
    putz(&s, shared ? cs_shared : "        private static int Now => Openfsd.Adapters.Text.Now;\n");
    putz(&s, "        private static string Put(string format, params object[] a) => string.Format(CultureInfo.InvariantCulture, format, a);\n"
             "        private static string Cut(string s, int n) => s == null || s.Length <= n ? s : s.Substring(0, char.IsHighSurrogate(s[n - 1]) ? n - 1 : n);\n");
    for (l = 0; l < nlangs; l++)
        if (strcmp(langs[l].plural, "one_other") != 0 && strcmp(langs[l].plural, "other") != 0)
            problem(NULL, 0, "%s: tools/text.c does not have the plural rule \"%s\" for C# yet", langs[l].tag, langs[l].plural);
    putz(&s, "        // Where a text with forms for numbers has the one for n: two for each language.\n"
             "        private static int Form(long n)\n        {\n            int now = Now;\n            switch (now)\n            {\n");
    for (l = 0; l < nlangs; l++)
        if (strcmp(langs[l].plural, "other") == 0)
            putf(&s, "                case %d: return %d;\n", l, 2 * l + 1);
    putz(&s, "                default: return 2 * now + (n == 1 ? 0 : 1);\n            }\n        }\n\n");
    for (i = 0; i < en->n; i++) {
        entry *e = &en->e[i];
        const char *names[MAX_ARGS], *types[MAX_ARGS], *name, *at = e->plural ? "Form(number)" : "Now";
        int cuts[MAX_ARGS], n = 0, k;
        if (!in_list(e->key, list))
            continue;
        if (is_log(e)) /* English for ever: one text, or its two forms */
            at = e->plural ? "number == 1 ? 0 : 1" : "0";
        name = cs_name(e->key);
        putf(&s, "        private static readonly string[] _%s = { ", name);
        for (l = 0; l < (is_log(e) ? 1 : all_langs()); l++)
            for (f = e->plural ? ONE : OTHER; f < FORMS; f += e->plural ? OTHER - ONE : 1) {
                put_cs(&s, cs_format(e, l, f, names, types, cuts, &n));
                putz(&s, ", ");
            }
        putz(&s, "};\n");
        if (n == 0 && !e->plural) {
            putf(&s, "        public static string %s => _%s[%s];\n", name, name, at);
            continue;
        }
        putf(&s, "        public static string %s(%s", name, e->plural ? "long number" : "");
        for (k = 0; k < n; k++)
            putf(&s, "%s%s @%s", k || e->plural ? ", " : "", types[k], names[k]);
        putf(&s, ") => Put(_%s[%s]", name, at);
        for (k = 0; k < n; k++)
            if (cuts[k] > 0)
                putf(&s, ", Cut(@%s, %d)", names[k], cuts[k]);
            else
                putf(&s, ", @%s", names[k]);
        putz(&s, ");\n");
    }
    putz(&s, "    }\n}\n");
    if (problems == 0)
        write_if_changed(path, &s);
}

/* ---- the rest ---- */

static void write_json(const char *section)
{
    language *en = &langs[0];
    size_t i, n = strlen(section);
    int f, first = 1;
    putchar('{');
    for (i = 0; i < en->n; i++) {
        entry *e = &en->e[i];
        if (e->section != n || strncmp(e->key, section, n) != 0)
            continue;
        for (f = 0; f < FORMS; f++) {
            const char *p;
            if (e->f[f] == NULL)
                continue;
            printf("%s\n  \"%s%s%s\": \"", first ? "" : ",", e->key + n + 1, e->plural ? "." : "", e->plural ? form_names[f] : "");
            first = 0;
            for (p = text_in(e, 0, f, 1); *p != '\0'; p++)
                if (*p == '"' || *p == '\\')
                    printf("\\%c", *p);
                else if (*p == '\n')
                    fputs("\\n", stdout);
                else
                    putchar(*p);
            putchar('"');
        }
    }
    puts("\n}");
}

static void write_keys(void)
{
    language *en = &langs[0];
    size_t i;
    for (i = 0; i < en->n; i++) {
        entry *e = &en->e[i];
        printf("%s\t%s\t%s\t%s\t%s:%d\n", e->key, c_name(e->key), strncmp(e->key, "ctl.", 4) == 0 ? sh_name(e->key) : "-",
               cs_name(e->key), e->file, e->line);
    }
}

/* Every language: no text twice, and a translation's against the English ones. */
static void check(void)
{
    int l, f;
    size_t i;
    for (l = 0; l < nlangs; l++) {
        language *g = &langs[l];
        size_t *o = need(malloc((g->n + 1) * sizeof *o));
        if (g->name == NULL || g->plural == NULL)
            problem(NULL, 0, "%s: [language] needs a name and plural", g->tag);
        for (i = 0; i < g->n; i++)
            o[i] = i;
        sort_of = g;
        qsort(o, g->n, sizeof *o, by_key);
        for (i = 1; i < g->n; i++) {
            entry *a = &g->e[o[i - 1]], *b = &g->e[o[i]];
            if (strcmp(a->key, b->key) == 0)
                problem(b->file, b->line, "%s is also at %s:%d", b->key, a->file, a->line);
            else if (strncmp(a->key, b->key, strlen(a->key)) == 0 && b->key[strlen(a->key)] == '.')
                problem(a->file, a->line, "%s is a text here and a section at %s:%d", a->key, b->file, b->line);
            else if (l == 0 && strcmp(c_name(a->key), c_name(b->key)) == 0)
                problem(b->file, b->line, "%s has the name of %s (%s:%d) in the code", b->key, a->key, a->file, a->line);
        }
        free(o);
        for (i = 0; i < g->n; i++) {
            entry *e = &g->e[i], *en = l == 0 ? e : find(&langs[0], e->key);
            if (en == NULL || is_log(e) * l != 0) {
                problem(e->file, e->line, en == NULL ? "%s is not in English" : "%s is a log line: those stay in English", e->key);
                continue;
            }
            if (e->plural != en->plural)
                problem(e->file, e->line, "%s: one has forms for numbers, the English one or this", e->key);
            else if (l == 0 && e->plural && (e->f[ONE] == NULL || e->f[ZERO] || e->f[TWO] || e->f[FEW] || e->f[MANY]))
                problem(e->file, e->line, "%s: English has the forms one and other", e->key);
            for (f = 0; f < FORMS; f++)
                if (e->f[f] != NULL) {
                    if (l == 0 && strlen(e->f[f]) > MAX_ENGLISH)
                        problem(e->file, e->line, "%s: more than %d bytes: a translation might not fit: make two texts of it", e->key,
                                MAX_ENGLISH);
                    check_max(e, e->f[f], en);
                    (void)against(e, e->f[f], en, en->f[f] != NULL ? en->f[f] : en->f[OTHER]);
                }
        }
    }
}

int main(int argc, char **argv)
{
    int i = 1;
    language *l = NULL;
    for (; i < argc; i++) {
        if (strcmp(argv[i], "--lang") == 0 && i + 1 < argc && nlangs < MAX_LANGS) {
            l = &langs[nlangs++];
            l->tag = argv[++i];
            if (strlen(l->tag) < 2 || strlen(l->tag) > 35 ||
                strspn(l->tag, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-") != strlen(l->tag)) {
                fprintf(stderr, "text: \"%s\" is not a language tag: a file's name is one, like de.toml or pt-BR.toml\n",
                        l->tag);
                return 2;
            }
        } else if (strcmp(argv[i], "--pseudo") == 0) {
            pseudo = 1;
        } else if (strncmp(argv[i], "--", 2) != 0 && l != NULL) {
            load(l, argv[i]);
        } else {
            break;
        }
    }
    if (nlangs == 0 || i == argc) {
        fprintf(stderr, "usage: text --lang en FILE... COMMAND... (see tools/text.c)\n");
        return 2;
    }
    if (problems == 0)
        check();
    for (; i < argc && problems == 0; i++) {
        if (strcmp(argv[i], "--c") == 0 && i + 1 < argc) {
            write_c(argv[++i]);
        } else if (strcmp(argv[i], "--sh") == 0 && i + 1 < argc) {
            write_sh(argv[++i], 0);
        } else if (strcmp(argv[i], "--sh-check") == 0 && i + 1 < argc) {
            write_sh(argv[++i], 1);
        } else if (strcmp(argv[i], "--cs") == 0 && i + 2 < argc) {
            write_cs(argv[i + 1], argv[i + 2]);
            i += 2;
        } else if (strcmp(argv[i], "--json") == 0 && i + 1 < argc) {
            write_json(argv[++i]);
        } else if (strcmp(argv[i], "--keys") == 0) {
            write_keys();
        } else {
            fprintf(stderr, "text: unknown command %s\n", argv[i]);
            return 2;
        }
    }
    return problems ? 1 : 0;
}
