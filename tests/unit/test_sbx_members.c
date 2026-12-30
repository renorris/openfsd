/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Every member that docs/schemas/ describes, in the files with all of them (every.airport.json,
 * every.scenario.json): given, left out, with a member beside it that nobody knows, at its smallest
 * and largest, and longer than that. A file that is read and written without a change is the same file:
 * nothing is lost, and nothing is added that was only worked out. What cannot be kept is an issue
 * that names the member. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"
#include "suites.h"

#include "core/buf.h"
#include "core/json.h"
#include "sweatbox/native.h"
#include "sweatbox/njson.h"

typedef struct {
    char *text;
    json_tok *t;
    int n;
    char *seen;              /* schema: the description of a member that was tried */
} doc;

static void doc_load(doc *d, const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t n;
    memset(d, 0, sizeof *d);
    d->text = calloc(1, 65536);
    d->t = calloc(8192, sizeof *d->t);
    d->seen = calloc(8192, 1);
    if (f == NULL || d->text == NULL || d->t == NULL || d->seen == NULL) {
        t_fail(__FILE__, __LINE__, "cannot read %s", path);
    } else {
        n = fread(d->text, 1, 65535, f);
        d->n = json_parse(slice_make(d->text, n), d->t, 8192);
        if (d->n <= 0)
            t_fail(__FILE__, __LINE__, "%s is not JSON", path);
    }
    if (f != NULL)
        fclose(f);
}

static void doc_free(doc *d)
{
    free(d->text);
    free(d->t);
    free(d->seen);
}

/* ---- a file with one thing changed ---------------------------------------------------------- */

enum { NONE, DROP, SET, ADD, BARE, TIMES };
typedef struct {
    int what, tok;           /* DROP: the member with this value. SET: this value becomes text. ADD: text in this object. */
    const char *text;        /* BARE: only the members in this list of names, "name at ". TIMES: the first element, n times */
    int n;
} edit;

static int in_names(slice name, const char *list)
{
    char z[40];
    if (name.n + 2u > sizeof z)
        return 0;
    memcpy(z, name.p, name.n);
    z[name.n] = ' ';
    z[name.n + 1u] = '\0';
    return strstr(list, z) != NULL;
}

static void copy(const doc *d, int i, const edit *e, buf *b)
{
    const json_tok *t = &d->t[i];
    int k, some = 0, o = t->kind == JSON_OBJECT;
    if (e->what == SET && e->tok == i) {
        buf_puts(b, e->text);
        return;
    }
    if (!o && t->kind != JSON_ARRAY) {
        if (t->kind == JSON_STRING)
            buf_putc(b, '"');
        buf_put_slice(b, t->raw);
        if (t->kind == JSON_STRING)
            buf_putc(b, '"');
        return;
    }
    buf_putc(b, o ? '{' : '[');
    if (e->what == TIMES && e->tok == i) {
        for (k = 0; k < e->n; k++) {
            if (k > 0)
                buf_putc(b, ',');
            copy(d, i + 1, e, b);
        }
        buf_putc(b, ']');
        return;
    }
    for (k = i + 1; k < t->end; k = d->t[k + o].end) {
        if (o && ((e->what == DROP && e->tok == k + 1) || (e->what == BARE && e->tok == i && !in_names(d->t[k].raw, e->text))))
            continue;
        if (some++)
            buf_putc(b, ',');
        if (o) {
            buf_putc(b, '"');
            buf_put_slice(b, d->t[k].raw);
            buf_puts(b, "\":");
        }
        copy(d, k + o, e, b);
    }
    if (e->what == ADD && e->tok == i) {
        if (some)
            buf_putc(b, ',');
        buf_puts(b, e->text);
    }
    buf_putc(b, o ? '}' : ']');
}

/* ---- reading and writing it ------------------------------------------------------------------ */

typedef struct {
    doc file, schema;
    int scenario;
    sbx_apt field;           /* the airport of every.*, for scenarios */
    int cases;
    char path[200];
} run;

static void compare(run *r, const char *what, const char *how, const buf *want, const buf *got)
{
    size_t i;
    t_checks++;
    if (want->len == got->len && memcmp(want->p, got->p, got->len) == 0)
        return;
    for (i = 0; i < want->len && i < got->len && want->p[i] == got->p[i]; i++)
        ;
    i = i > 60 ? i - 60 : 0;
    t_fail(__FILE__, __LINE__, "%s, %s%s: expected ...%.150s... but it is ...%.150s...", r->path, what, how,
           want->p + (i < want->len ? i : 0), got->len > i ? got->p + i : "");
}

/* The names of the issues it must have: "" none at all, NULL whatever. */
static void check_issues(run *r, const char *what, const sbx_issues *is, const char *member)
{
    size_t i;
    int named = 0;
    t_checks++;
    for (i = 0; member != NULL && member[0] && i < is->n; i++)
        named |= is->v[i].severity >= SBX_WARN && strstr(is->v[i].text, member) != NULL;
    if (member != NULL && (member[0] ? !named : is->n > 0))
        t_fail(__FILE__, __LINE__, "%s, %s: %s%s", r->path, what, member[0] ? "no issue names it: " : "an issue: ",
               is->n > 0 ? is->v[0].text : "none at all");
}

/* Read the file with a change and write it. expected: another change with the same meaning, NULL: the same. */
static void round_trip(run *r, const char *what, const edit *e, const edit *expected, const char *issue)
{
    buf plain, in, want, got;
    sbx_issues is;
    int state;
    r->cases++;
    buf_init(&plain, SBX_FILE_MAX);
    buf_init(&in, SBX_FILE_MAX);
    buf_init(&want, SBX_FILE_MAX);
    buf_init(&got, SBX_FILE_MAX);
    sbx_issues_init(&is);
    copy(&r->file, 0, e, &plain);
    T_EQ_INT(nj_layout(buf_slice(&plain), 0, &in), 0);
    buf_reset(&plain);
    copy(&r->file, 0, expected != NULL ? expected : e, &plain);
    T_EQ_INT(nj_layout(buf_slice(&plain), 0, &want), 0);
    buf_putc(&want, '\0');
    if (!r->scenario) {
        sbx_apt a, c;
        T_EQ_INT(sbx_airport_read(buf_slice(&in), &a, &is, NULL), 0);
        check_issues(r, what, &is, issue);
        if (issue == NULL || issue[0] == '\0') {
            T_EQ_INT(sbx_apt_copy(&c, &a), 0);
            T_ASSERT(sbx_apt_equal(&a, &c));
            sbx_apt_free(&a);
            T_EQ_INT(sbx_airport_write(&c, &got), 0);
            buf_putc(&got, '\0');
            compare(r, what, "", &want, &got);
            sbx_apt_free(&c);
        } else {
            sbx_apt_free(&a);
        }
    }
    /* as it was read; with the airport at hand, which gives everything a place and a height; and as an editor
     * without the airport has it, for which a position is all there is */
    for (state = 0; r->scenario && state < 3; state++) {
        static const char *const how[] = {"", " (with the airport)", " (without the airport)"};
        sbx_air a, c;
        size_t i;
        sbx_issues_free(&is);
        sbx_issues_init(&is);
        T_EQ_INT(sbx_scenario_read(buf_slice(&in), &a, &is, NULL), 0);
        check_issues(r, what, &is, issue);
        if (issue != NULL && issue[0] != '\0') {
            sbx_air_free(&a);
            break;
        }
        if (state == 1)
            sbx_air_resolve(&a, &r->field, NULL);
        for (i = 0; state == 2 && i < a.n; i++)
            a.e[i].ac.resolved = a.e[i].is_ac && a.e[i].ac.at == SBX_AT_POSITION;
        T_EQ_INT(sbx_air_copy(&c, &a), 0);
        T_ASSERT(sbx_air_equal(&a, &c));
        sbx_air_free(&a);
        buf_reset(&got);
        T_EQ_INT(sbx_scenario_write(&c, &got), 0);
        buf_putc(&got, '\0');
        compare(r, what, how[state], &want, &got);
        sbx_air_free(&c);
    }
    sbx_issues_free(&is);
    buf_free(&plain);
    buf_free(&in);
    buf_free(&want);
    buf_free(&got);
}

/* ---- along the schema ------------------------------------------------------------------------ */

/* A word of a schema, or of what it refers to. */
static int word(const doc *s, int at, const char *name)
{
    int i = json_get(s->t, at, name), ref = json_get(s->t, at, "$ref");
    if (i >= 0 || ref < 0)
        return i;
    if (s->t[ref].raw.n <= 8)
        return -1;
    {
        char def[40];
        slice d = slice_drop(s->t[ref].raw, 8); /* "#/$defs/" */
        size_t n = d.n < sizeof def ? d.n : sizeof def - 1u;
        memcpy(def, d.p, n);
        def[n] = '\0';
        ref = json_get(s->t, json_get(s->t, 0, "$defs"), def);
    }
    return ref >= 0 ? word(s, ref, name) : -1;
}

static int listed(const doc *s, int list, slice name)
{
    int i;
    for (i = list + 1; list >= 0 && i < s->t[list].end; i = s->t[i].end)
        if (slice_eq(s->t[i].raw, name))
            return 1;
    return 0;
}

static int has_all(const doc *s, int required, const doc *f, int obj)
{
    int i;
    char name[40];
    for (i = required + 1; required >= 0 && i < s->t[required].end; i++) {
        snprintf(name, sizeof name, "%.*s", (int)s->t[i].raw.n, s->t[i].raw.p);
        if (json_get(f->t, obj, name) < 0)
            return 0;
    }
    return 1;
}

/* The part of the schema that is about this value: of several, or of an entry that may be a heading. */
static int about(const run *r, int at, int v)
{
    const doc *s = &r->schema;
    int one = word(s, at, "oneOf"), i;
    if (json_get(s->t, at, "if") >= 0)
        return json_get(s->t, at, json_get(r->file.t, v, "callsign") >= 0 ? "else" : "then");
    for (i = one + 1; one >= 0 && i < s->t[one].end; i = s->t[i].end)
        if (has_all(s, json_get(s->t, i, "required"), &r->file, v))
            return i;
    return at;
}

static double number(const doc *s, int at, double otherwise)
{
    double v;
    return at >= 0 && json_double(&s->t[at], &v) == 0 ? v : otherwise;
}

/* A value that need not be said, or is written another way: what is expected instead. */
static const edit *silent(const run *r, const char *name, int v, const char *text, edit *out)
{
    static const struct {
        const char *path, *name, *value, *instead; /* NULL: it is not there */
    } t[] = {
        {"ends/", "displaced", "0", NULL}, {"", "width", "0", NULL}, {"", "after", "0", NULL}, {"/plan", "altitude", "0", NULL},
        {"", "radial", "0", "360"}, {"/1/at", "heading", "0", "360"}, {"/4/at", "heading", "0", NULL},
        {"/4/at", "heading", "360", NULL}, {"holds/0", "kind", "\"runway\"", NULL}, {"aircraft/1", "transponder", "\"standby\"", NULL},
    };
    size_t i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        if (strstr(r->path, t[i].path) != NULL && strcmp(name, t[i].name) == 0 && strcmp(text, t[i].value) == 0) {
            out->what = t[i].instead != NULL ? SET : DROP;
            out->tok = v;
            out->text = t[i].instead;
            return out;
        }
    }
    return NULL;
}

static void with_value(run *r, const char *what, const char *name, int v, const char *text, const char *issue)
{
    edit e = {SET, 0, NULL, 0}, x = {NONE, 0, NULL, 0};
    e.tok = v;
    e.text = text;
    if (strcmp(name, "type") == 0 && issue != NULL && issue[0] == '\0')
        issue = NULL; /* of a type that nobody knows it wants the engine */
    round_trip(r, what, &e, silent(r, name, v, text, &x), issue);
}

/* A member: its value at v, described at s. */
static void try_member(run *r, const char *name, int s, int v, int required)
{
    const doc *d = &r->schema;
    edit e = {DROP, 0, NULL, 0};
    char text[1100], what[120];
    const int missed = (strcmp(name, "icao") == 0 && strstr(r->path, "/airports") == NULL) || strcmp(name, "elevation") == 0 || strcmp(name, "type") == 0 ||
                       strcmp(name, "engine") == 0; /* there is a warning about it, each time */
    int at, i, k;
    double lo, hi;
    e.tok = v;
    if (strcmp(r->path, "/aircraft/0") == 0) /* a heading without its text is nothing at all */
        round_trip(r, "left out", &e, NULL, "callsign");
    else
        round_trip(r, "left out", &e, NULL, required || missed ? name : "");
    if (missed)
        round_trip(r, "left out", &e, NULL, NULL);
    at = word(d, s, "enum");
    for (i = at + 1; at >= 0 && i < d->t[at].end; i++) {
        snprintf(text, sizeof text, "\"%.*s\"", (int)d->t[i].raw.n, d->t[i].raw.p);
        with_value(r, text, name, v, text, "");
    }
    at = word(d, s, "examples");
    for (i = at + 1; at >= 0 && i < d->t[at].end; i = d->t[i].end) {
        edit none = {NONE, 0, NULL, 0};
        buf b;
        buf_init(&b, sizeof text);
        copy(d, i, &none, &b);
        buf_putc(&b, '\0');
        with_value(r, "an example", name, v, b.p, "");
        buf_free(&b);
    }
    lo = number(d, word(d, s, "minimum"), 1);
    hi = number(d, word(d, s, "maximum"), -1);
    if (lo <= hi) {
        snprintf(text, sizeof text, "%g", lo);
        with_value(r, "at its smallest", name, v, text, "");
        snprintf(text, sizeof text, "%.0f", hi);
        with_value(r, "at its largest", name, v, text, "");
        snprintf(text, sizeof text, "%g", lo - 0.1);
        with_value(r, "too small", name, v, text, name);
        snprintf(text, sizeof text, "%.0f", hi + 1);
        with_value(r, "too large", name, v, text, name);
    }
    i = (int)number(d, word(d, s, "maxLength"), 0);
    at = word(d, s, "pattern");
    if (i == 0 && at >= 0 && d->t[at].raw.n > 4) { /* "[A-Z]{2,10}$": as many as that */
        slice p = d->t[at].raw;
        while (p.n > 0 && p.p[0] != '{')
            p = slice_drop(p, 1);
        while (p.n > 0 && p.p[0] != ',')
            p = slice_drop(p, 1);
        if (p.n > 3 && slice_to_int(slice_make(p.p + 1, p.n - 3u), 1, 100, &i) != 0)
            i = 0;
    }
    for (k = 0; i > 0 && k < 2; k++) {
        T_ASSERT(i + 4 < (int)sizeof text);
        text[0] = '"';
        memset(text + 1, 'A', (size_t)(i + k));
        memcpy(text + 1 + i + k, "\"", 2);
        snprintf(what, sizeof what, "%d characters", i + k);
        with_value(r, what, name, v, text, k ? name : "");
    }
    i = (int)number(d, word(d, s, "maxItems"), 0);
    if (r->file.t[v].kind == JSON_ARRAY && i > 2 && i <= 200 && strcmp(name, "airports") != 0) { /* each of those is there once */
        for (k = 0; k < 2; k++) {
            e.what = TIMES;
            e.n = i + k;
            snprintf(what, sizeof what, "%d of them", i + k);
            round_trip(r, what, &e, NULL, k ? name : "");
        }
    }
}

static void try_value(run *r, int s, int v)
{
    const doc *f = &r->file;
    size_t was = strlen(r->path);
    int i, n = 0, props, items, required, all = word(&r->schema, s, "properties"); /* all: with any of several */
    s = about(r, s, v);
    if (f->t[v].kind == JSON_ARRAY) {
        items = word(&r->schema, s, "items");
        for (i = v + 1; items >= 0 && i < f->t[v].end; i = f->t[i].end, n++) {
            snprintf(r->path + was, sizeof r->path - was, "/%d", n);
            try_value(r, items, i);
        }
        r->path[was] = '\0';
        return;
    }
    if (f->t[v].kind != JSON_OBJECT)
        return;
    if (strcmp(r->path, "/airport") == 0 || strstr(r->path, "/layout") != NULL) /* every.airport.json is that one */
        return;
    props = word(&r->schema, s, "properties");
    required = word(&r->schema, s, "required");
    if (props >= 0) {
        edit e = {ADD, 0, NULL, 0};
        char bare[200] = "";
        size_t k = 0;
        e.tok = v;
        e.text = "\"x-new\":{\"list\":[1,\"two, \\\"three\\\"\",{\"deep\":null}],\"on\":true},\"x\":\"\"";
        round_trip(r, "with members nobody knows", &e, NULL, "");
        /* and with nothing it can do without */
        for (i = required + 1; required >= 0 && i < r->schema.t[required].end; i++)
            k += (size_t)snprintf(bare + k, sizeof bare - k, "%.*s ", (int)r->schema.t[i].raw.n, r->schema.t[i].raw.p);
        e.what = BARE;
        e.text = bare;
        /* an airport about which nothing is said is only its code, and a scenario without another airport is version 1 */
        if (required >= 0 && strstr(r->path, "/airports") == NULL && (r->path[0] != '\0' || json_get(f->t, v, "airports") < 0))
            round_trip(r, "with only what it needs", &e, NULL, NULL);
    }
    for (i = v + 1; i < f->t[v].end; i = f->t[i + 1].end) {
        char name[40];
        int p;
        snprintf(name, sizeof name, "%.*s", (int)f->t[i].raw.n, f->t[i].raw.p);
        p = props >= 0 ? json_get(r->schema.t, props, name) : word(&r->schema, s, "additionalProperties"); /* any name */
        if (p < 0 && all >= 0)
            p = json_get(r->schema.t, all, name);
        snprintf(r->path + was, sizeof r->path - was, "/%s", name);
        if (p < 0) {
            t_fail(__FILE__, __LINE__, "%s is not in the schema", r->path);
        } else {
            r->schema.seen[p] = 1;
            if (strcmp(name, "format") != 0 && strcmp(name, "version") != 0 &&
                (strcmp(name, "icao") != 0 || json_get(f->t, v, "layout") < 0)) { /* the layout has it too */
                r->path[was] = '\0';
                try_member(r, name, p, i + 1, listed(&r->schema, required, f->t[i].raw));
                snprintf(r->path + was, sizeof r->path - was, "/%s", name);
                try_value(r, p, i + 1);
            }
        }
        r->path[was] = '\0';
    }
}

/* Is there a member that no file had? */
static void all_seen(const doc *s)
{
    int i, k;
    for (i = 1; i < s->n; i++) {
        if (s->t[i].kind != JSON_OBJECT || !slice_eq_cstr(s->t[i - 1].raw, "properties"))
            continue;
        for (k = i + 1; k < s->t[i].end; k = s->t[k + 1].end)
            if (s->t[k + 1].kind == JSON_OBJECT && !s->seen[k + 1] && !slice_eq_cstr(s->t[k].raw, "format"))
                t_fail(__FILE__, __LINE__, "nothing was tried with \"%.*s\"", (int)s->t[k].raw.n, s->t[k].raw.p);
    }
}

void suite_sbx_members(void)
{
    static const char *const files[3][2] = {
        {"tests/fixtures/sweatbox/every.airport.json", "docs/schemas/airport.schema.json"},
        {"tests/fixtures/sweatbox/every.scenario.json", "docs/schemas/scenario.schema.json"},
        {"tests/fixtures/sweatbox/several.scenario.json", "docs/schemas/scenario.schema.json"},
    };
    static char seen[8192]; /* what the first scenario had: the two together have every member */
    run r;
    int i;
    for (i = 0; i < 3; i++) {
        T_CASE(i == 2 ? "each member of a scenario with several airports" : i ? "each member of a scenario" : "each member of an airport");
        memset(&r, 0, sizeof r);
        r.scenario = i > 0;
        doc_load(&r.file, files[i][0]);
        doc_load(&r.schema, files[i][1]);
        if (r.file.n > 0 && r.schema.n > 0) {
            if (i) {
                doc a;
                doc_load(&a, files[0][0]);
                T_EQ_INT(sbx_airport_read(slice_cstr(a.text), &r.field, NULL, NULL), 0);
                doc_free(&a);
            }
            if (i == 2)
                memcpy(r.schema.seen, seen, sizeof seen);
            try_value(&r, 0, 0);
            if (i == 1)
                memcpy(seen, r.schema.seen, sizeof seen);
            else
                all_seen(&r.schema);
            T_ASSERT(r.cases > (i == 2 ? 100 : 150));
            if (i)
                sbx_apt_free(&r.field);
        }
        doc_free(&r.file);
        doc_free(&r.schema);
    }
}
