/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The scenario editor's model: see airedit.h. Aircraft by the dozen are made
 * in airgen.c. */
#include "gui/airedit.h"

#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "gui/aptedit.h"
#include "gui/model.h"
#include "gui/sbxadd.h"
#include "sweatbox/cmd.h"
#include "sweatbox/native.h"
#include "sweatbox/types.h"
#include "text/gui.h"

#define NONE ((size_t)-1)
#define FT_PER_NM 6076.115486
#define PI 3.14159265358979323846
#define DEG (PI / 180.0)

enum { K_HEAD = 1, K_PLACE = 0x100, K_ALT, K_SPEED, K_HEADING, K_DRAG, K_TIME, K_SPREAD };

/* ---- small things ------------------------------------------------------------------------ */

static void put(char *out, size_t cap, const char *a, const char *b, const char *c)
{
    gm_str s;
    if (out == NULL || cap == 0)
        return;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, a);
    if (b != NULL)
        gm_str_puts(&s, b);
    if (c != NULL)
        gm_str_puts(&s, c);
}

static int refuse(char *why, size_t cap, const char *text)
{
    put(why, cap, text, NULL, NULL);
    return -1;
}

/* The same with a text that has placeholders. */
static int refuse_with(char *why, size_t cap, const char *fmt, ...) TEXT_PRINTF(3, 4);
static int refuse_with(char *why, size_t cap, const char *fmt, ...)
{
    va_list ap;
    if (why == NULL || cap == 0)
        return -1;
    va_start(ap, fmt);
    (void)text_vsnprintf(why, cap, fmt, ap);
    va_end(ap);
    return -1;
}

/* Before anything is worked out for them. */
static int no_room(const aed *e, size_t more, char *why, size_t cap)
{
    const int most = (int)SBX_AIR_MAX_ENTRIES;
    int left;
    if (e->d.n + more <= SBX_AIR_MAX_ENTRIES)
        return 0;
    if (e->d.n >= SBX_AIR_MAX_ENTRIES)
        return refuse_with(why, cap, T(gui_scenario_why_full), most);
    left = most - (int)e->d.n;
    return refuse_with(why, cap, TN(gui_scenario_why_room, left), most, left);
}

static char up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c; }
static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_alnum(char c) { return is_digit(c) || (up(c) >= 'A' && up(c) <= 'Z'); }

static int same(const char *a, const char *b)
{
    while (*a && up(*a) == up(*b)) {
        a++;
        b++;
    }
    return up(*a) == up(*b);
}

/* Without blanks around it; caps: in capitals; control characters become
 * blanks. 0, or -1: too long. */
static int tidy(const char *z, char *out, size_t cap, int caps)
{
    size_t n = 0;
    while (*z != '\0' && ((unsigned char)*z <= ' ' || *z == 0x7F))
        z++;
    for (; *z; z++) {
        if (n + 1u >= cap)
            return -1;
        out[n++] = (unsigned char)*z < 0x20u || *z == 0x7F ? ' ' : caps ? up(*z) : *z;
    }
    while (n > 0 && out[n - 1u] == ' ')
        n--;
    out[n] = '\0';
    return 0;
}

static char *dup(const char *z)
{
    size_t n = strlen(z) + 1u;
    char *p = malloc(n);
    if (p != NULL)
        memcpy(p, z, n);
    return p;
}

static const char *or_empty(const char *z) { return z != NULL ? z : ""; }

static int grow(void **v, size_t *cap, size_t need, size_t size)
{
    size_t c = *cap ? *cap : 16u;
    void *p;
    if (need <= *cap)
        return 0;
    while (c < need)
        c *= 2u;
    p = realloc(*v, c * size);
    if (p == NULL)
        return -1;
    *v = p;
    *cap = c;
    return 0;
}

static void put_num(gm_str *s, double v, int most)
{
    int d;
    for (d = 0; d < most; d++) {
        double k = pow(10.0, d);
        if (fabs(floor(v * k + 0.5) / k - v) < 1e-7)
            break;
    }
    gm_str_fixed(s, v, d);
}

/* ---- entries ------------------------------------------------------------------------------- */

static void ent_free(sbx_air_entry *x)
{
    if (x->is_ac)
        sbx_acdef_free(&x->ac);
    free(x->text);
    free(x->extra);
    memset(x, 0, sizeof *x);
}

static int ent_copy(sbx_air_entry *out, const sbx_air_entry *x)
{
    memset(out, 0, sizeof *out);
    out->is_ac = x->is_ac;
    out->line = x->line;
    if (x->is_ac && sbx_acdef_copy(&out->ac, &x->ac) != 0) {
        memset(out, 0, sizeof *out);
        return -1;
    }
    if ((x->text != NULL && (out->text = dup(x->text)) == NULL) || (x->extra != NULL && (out->extra = dup(x->extra)) == NULL)) {
        ent_free(out);
        return -1;
    }
    return 0;
}

static void ents_free(sbx_air_entry *v, size_t n)
{
    while (n > 0)
        ent_free(&v[--n]);
    free(v);
}

static int near_same(double a, double b) { return a == b; }

/* What the user gave, not what is worked out from it. */
static int def_equal(const sbx_acdef *a, const sbx_acdef *b)
{
    size_t i;
    if (strcmp(a->callsign, b->callsign) != 0 || strcmp(a->type, b->type) != 0 || a->engine != b->engine ||
        a->rules != b->rules || strcmp(a->dep, b->dep) != 0 || strcmp(a->arr, b->arr) != 0 ||
        a->cruise_ft != b->cruise_ft || strcmp(a->route, b->route) != 0 || strcmp(a->remarks, b->remarks) != 0 ||
        a->squawk != b->squawk || a->mode != b->mode || a->delay_s != b->delay_s || a->ncmd != b->ncmd ||
        strcmp(a->note, b->note) != 0 || a->at != b->at || a->have_alt != b->have_alt ||
        a->have_speed != b->have_speed || strcmp(or_empty(a->extra), or_empty(b->extra)) != 0 ||
        sbx_acdef_unsaid(a, SBX_AC_UNSAID) != sbx_acdef_unsaid(b, SBX_AC_UNSAID))
        return 0;
    for (i = 0; i < a->ncmd; i++)
        if (strcmp(a->cmd[i], b->cmd[i]) != 0)
            return 0;
    if (a->at == SBX_AT_POSITION)
        return near_same(a->pos.lat, b->pos.lat) && near_same(a->pos.lon, b->pos.lon) &&
               near_same(a->alt_ft, b->alt_ft) && near_same(a->speed_kt, b->speed_kt) &&
               near_same(a->heading, b->heading);
    return strcmp(a->at_name, b->at_name) == 0 && near_same(a->at_nm, b->at_nm) &&
           near_same(a->at_bearing, b->at_bearing) && (!a->have_alt || near_same(a->alt_ft, b->alt_ft)) &&
           (!a->have_speed || near_same(a->speed_kt, b->speed_kt));
}

static int ent_equal(const sbx_air_entry *a, const sbx_air_entry *b)
{
    if (a->is_ac != b->is_ac)
        return 0;
    return a->is_ac ? def_equal(&a->ac, &b->ac) : strcmp(or_empty(a->text), or_empty(b->text)) == 0 &&
                                                      strcmp(or_empty(a->extra), or_empty(b->extra)) == 0;
}

static size_t ent_bytes(const sbx_air_entry *x)
{
    size_t n = sizeof *x + sizeof(unsigned), i;
    if (x->text != NULL)
        n += strlen(x->text);
    if (x->extra != NULL)
        n += strlen(x->extra);
    if (x->is_ac)
        for (i = 0; i < x->ac.ncmd; i++)
            n += strlen(x->ac.cmd[i]) + 16u;
    return n;
}

static void head_free(aed_head *h)
{
    free(h->briefing);
    memset(h, 0, sizeof *h);
}

static int head_copy(aed_head *out, const aed_head *h)
{
    *out = *h;
    out->briefing = h->briefing != NULL ? dup(h->briefing) : NULL;
    return h->briefing != NULL && out->briefing == NULL ? -1 : 0;
}

static int head_equal(const aed_head *a, const aed_head *b)
{
    return strcmp(a->title, b->title) == 0 && strcmp(a->airport, b->airport) == 0 && a->embed == b->embed &&
           strcmp(or_empty(a->briefing), or_empty(b->briefing)) == 0;
}

/* ---- the view ------------------------------------------------------------------------------- */

static unsigned cur_id(const aed *e) { return e->cur < e->nview ? e->id[e->view[e->cur]] : 0u; }

static int col_number(const sbx_acdef *d, int col, double *v)
{
    switch (col) {
    case AED_C_CRUISE: *v = d->cruise_ft; return 1;
    case AED_C_SQUAWK: *v = d->squawk; return 1;
    case AED_C_AFTER: *v = d->delay_s; return 1;
    default: return 0;
    }
}

/* Text with its numbers in their order: "2" before "10". */
int aed_natural(const char *a, const char *b)
{
    while (*a && *b) {
        if (is_digit(*a) && is_digit(*b)) {
            size_t i = 0, j = 0, k;
            while (*a == '0' && is_digit(a[1]))
                a++;
            while (*b == '0' && is_digit(b[1]))
                b++;
            while (is_digit(a[i]))
                i++;
            while (is_digit(b[j]))
                j++;
            if (i != j)
                return i < j ? -1 : 1;
            for (k = 0; k < i; k++)
                if (a[k] != b[k])
                    return a[k] < b[k] ? -1 : 1;
            a += i;
            b += j;
            continue;
        }
        if (up(*a) != up(*b))
            return (unsigned char)up(*a) < (unsigned char)up(*b) ? -1 : 1;
        a++;
        b++;
    }
    return *a ? 1 : *b ? -1 : 0;
}

static int row_cmp(const aed *e, size_t a, size_t b)
{
    const sbx_acdef *x = &e->d.e[a].ac, *y = &e->d.e[b].ac;
    double p, q;
    int c;
    if (col_number(x, e->sort, &p) && col_number(y, e->sort, &q)) {
        c = p < q ? -1 : p > q;
    } else {
        char s[AED_CELL], t[AED_CELL];
        switch (e->sort) {
        case AED_C_PLACE:
            c = x->at - y->at;
            if (c == 0 && x->at != SBX_AT_POSITION) {
                c = aed_natural(x->at_name, y->at_name);
                if (c == 0)
                    c = x->at_nm < y->at_nm ? -1 : x->at_nm > y->at_nm;
            }
            break;
        case AED_C_CALLSIGN: c = aed_natural(x->callsign, y->callsign); break;
        case AED_C_TYPE: c = aed_natural(x->type, y->type); break;
        case AED_C_DEP: c = aed_natural(x->dep, y->dep); break;
        case AED_C_ARR: c = aed_natural(x->arr, y->arr); break;
        case AED_C_ROUTE: c = aed_natural(x->route, y->route); break;
        case AED_C_REMARKS: c = aed_natural(x->remarks, y->remarks); break;
        case AED_C_RULES: c = x->rules - y->rules; break;
        case AED_C_XPDR: c = x->mode - y->mode; break;
        case AED_C_ENGINE: c = x->engine - y->engine; break;
        case AED_C_NOTE: c = aed_natural(x->note, y->note); break;
        default:
            (void)aed_find_id(e, 0);
            s[0] = t[0] = '\0';
            if (x->ncmd > 0)
                put(s, sizeof s, x->cmd[0], NULL, NULL);
            if (y->ncmd > 0)
                put(t, sizeof t, y->cmd[0], NULL, NULL);
            c = aed_natural(s, t);
            break;
        }
    }
    if (e->sort_down)
        c = -c;
    return c != 0 ? c : a < b ? -1 : a > b; /* equal ones as in the file */
}

/* Merge sort: qsort has no way to tell it the editor. */
static void sort_rows(const aed *e, size_t *v, size_t *t, size_t n)
{
    size_t m = n / 2u, i = 0, j = m, k = 0;
    if (n < 2)
        return;
    sort_rows(e, v, t, m);
    sort_rows(e, v + m, t, n - m);
    while (i < m || j < n)
        t[k++] = j >= n || (i < m && row_cmp(e, v[i], v[j]) <= 0) ? v[i++] : v[j++];
    memcpy(v, t, n * sizeof *v);
}

static int view_room(aed *e) { return grow((void **)&e->view, &e->capview, e->d.n + 1u, sizeof *e->view); }

/* Entries came, went or moved: the rows there were stay in their order (order:
 * their ids), new ones come behind the one they follow. */
static void view_again(aed *e, const unsigned *order, size_t n)
{
    size_t i, k = 0;
    size_t *where;
    if (view_room(e) != 0)
        return;
    if (e->sort < 0) {
        for (i = 0; i < e->d.n; i++)
            e->view[i] = i;
        e->nview = e->d.n;
        return;
    }
    where = malloc(((size_t)e->next_id + 1u) * sizeof *where);
    if (where == NULL) {
        e->sort = -1;
        view_again(e, NULL, 0);
        return;
    }
    for (i = 0; i <= e->next_id; i++)
        where[i] = NONE;
    for (i = 0; i < e->d.n; i++)
        where[e->id[i]] = i;
    for (i = 0; i < n; i++) {
        size_t at = where[order[i]];
        if (at != NONE && e->d.e[at].is_ac) {
            e->view[k++] = at;
            where[order[i]] = NONE;
        }
    }
    for (i = 0; i < e->d.n; i++) { /* the new ones */
        size_t j, to = k;
        if (where[e->id[i]] == NONE || !e->d.e[i].is_ac)
            continue;
        for (j = 0; i > 0 && j < k; j++)
            if (e->view[j] == i - 1u)
                to = j + 1u;
        memmove(e->view + to + 1u, e->view + to, (k - to) * sizeof *e->view);
        e->view[to] = i;
        k++;
    }
    e->nview = k;
    free(where);
}

static unsigned *view_ids(const aed *e)
{
    unsigned *v = malloc((e->nview + 1u) * sizeof *v);
    size_t i;
    if (v != NULL)
        for (i = 0; i < e->nview; i++)
            v[i] = e->id[e->view[i]];
    return v;
}

size_t aed_find_id(const aed *e, unsigned id)
{
    size_t i;
    for (i = 0; id != 0 && i < e->nview; i++)
        if (e->id[e->view[i]] == id)
            return i;
    return e->nview;
}

size_t aed_row_of(const aed *e, size_t entry)
{
    size_t i;
    if (e->sort < 0)
        return entry < e->nview ? entry : e->nview;
    for (i = 0; i < e->nview; i++)
        if (e->view[i] == entry)
            return i;
    return e->nview;
}

const sbx_air_entry *aed_row(const aed *e, size_t row) { return row < e->nview ? &e->d.e[e->view[row]] : NULL; }

const sbx_acdef *aed_aircraft(const aed *e, size_t row)
{
    const sbx_air_entry *x = aed_row(e, row);
    return x != NULL && x->is_ac ? &x->ac : NULL;
}

const sbx_acdef *aed_current(const aed *e) { return aed_aircraft(e, e->cur); }

static void clamp(aed *e, unsigned id, size_t row)
{
    size_t r = id != 0 ? aed_find_id(e, id) : e->nview;
    e->cur = r < e->nview ? r : row < e->nview ? row : e->nview > 0 ? e->nview - 1u : 0u;
}

void aed_sort(aed *e, int col, int down)
{
    size_t i, k = 0;
    unsigned id = cur_id(e);
    size_t *t;
    if (view_room(e) != 0)
        return;
    e->sort = col >= 0 && col < AED_COLS ? col : -1;
    e->sort_down = down != 0;
    for (i = 0; i < e->d.n; i++)
        if (e->sort < 0 || e->d.e[i].is_ac)
            e->view[k++] = i;
    e->nview = k;
    if (e->sort >= 0) {
        t = malloc((k + 1u) * sizeof *t);
        if (t != NULL)
            sort_rows(e, e->view, t, k);
        free(t);
    }
    clamp(e, id, 0);
}

/* ---- steps ------------------------------------------------------------------------------------ */

static void step_free(aed_step *s)
{
    ents_free(s->was, s->nwas);
    ents_free(s->is, s->nis);
    free(s->was_id);
    free(s->is_id);
    if (s->was_head != NULL)
        head_free(s->was_head);
    if (s->is_head != NULL)
        head_free(s->is_head);
    free(s->was_head);
    free(s->is_head);
    free(s->was_sel);
    free(s->is_sel);
    memset(s, 0, sizeof *s);
}

static void drop_future(aed *e)
{
    while (e->nfuture > 0)
        step_free(&e->future[--e->nfuture]);
}

static void drop_before(aed *e)
{
    sbx_air_free(&e->before);
    free(e->before_id);
    e->before_id = NULL;
    head_free(&e->before_head);
    free(e->before_sel);
    e->before_sel = NULL;
    e->nbefore_sel = 0;
    e->open = 0;
    e->open_key = 0;
}

static unsigned *marked_ids(const aed *e, size_t *n)
{
    unsigned *v = malloc((e->nmark + 1u) * sizeof *v);
    size_t i;
    *n = 0;
    if (v != NULL)
        for (i = 0; i < e->d.n; i++)
            if (e->mark[i])
                v[(*n)++] = e->id[i];
    return v;
}

static void mark_ids(aed *e, const unsigned *v, size_t n)
{
    size_t i, k;
    e->nmark = 0;
    for (i = 0, k = 0; i < e->d.n; i++) { /* both in the order of the file, as far as it is the same */
        size_t j = k;
        e->mark[i] = 0;
        while (j < n && v[j] != e->id[i])
            j++;
        if (j == n)
            for (j = 0; j < k && v[j] != e->id[i]; j++)
                ;
        if (j < n && v[j] == e->id[i]) {
            e->mark[i] = 1;
            e->nmark++;
            k = j + 1u;
        }
    }
}

static int room(aed *e, size_t need)
{
    size_t cap = e->capid, was = cap;
    if (need <= cap)
        return 0;
    if (grow((void **)&e->id, &cap, need, sizeof *e->id) != 0)
        return -1;
    {
        unsigned char *m = realloc(e->mark, cap);
        if (m == NULL)
            return -1; /* id is larger than capid says: harmless */
        memset(m + was, 0, cap - was);
        e->mark = m;
    }
    e->capid = cap;
    return 0;
}

static void touch(aed *e) { e->rev = ++e->clock; }

/* Entries [at, at + nold) become copies of these. */
static int splice(aed *e, size_t at, size_t nold, const sbx_air_entry *v, const unsigned *id, size_t n)
{
    sbx_air_entry *w = malloc((n + 1u) * sizeof *w);
    size_t i, total = e->d.n - nold + n;
    if (w == NULL)
        return -1;
    for (i = 0; i < n; i++)
        if (ent_copy(&w[i], &v[i]) != 0) {
            ents_free(w, i);
            return -1;
        }
    if (room(e, total + 1u) != 0 || grow((void **)&e->d.e, &e->d.cap, total + 1u, sizeof *e->d.e) != 0) {
        ents_free(w, n);
        return -1;
    }
    for (i = 0; i < nold; i++) {
        ent_free(&e->d.e[at + i]);
        e->nmark -= e->mark[at + i] != 0;
    }
    memmove(e->d.e + at + n, e->d.e + at + nold, (e->d.n - at - nold) * sizeof *e->d.e);
    memmove(e->id + at + n, e->id + at + nold, (e->d.n - at - nold) * sizeof *e->id);
    memmove(e->mark + at + n, e->mark + at + nold, e->d.n - at - nold);
    if (n > 0) {
        memcpy(e->d.e + at, w, n * sizeof *w);
        memcpy(e->id + at, id, n * sizeof *id);
    }
    memset(e->mark + at, 0, n);
    e->d.n = total;
    free(w);
    return 0;
}

static int begin(aed *e, const char *label, unsigned key)
{
    if (e->open && key != 0 && key == e->open_key) {
        touch(e);
        return 0;
    }
    aed_seal(e);
    if (sbx_air_copy(&e->before, &e->d) != 0)
        return -1;
    e->before_id = malloc((e->d.n + 1u) * sizeof *e->before_id);
    e->before_sel = marked_ids(e, &e->nbefore_sel);
    if (e->before_id == NULL || e->before_sel == NULL || head_copy(&e->before_head, &e->head) != 0) {
        drop_before(e);
        return -1;
    }
    memcpy(e->before_id, e->id, e->d.n * sizeof *e->id);
    e->before_cur = cur_id(e);
    e->before_rev = e->rev;
    put(e->open_label, sizeof e->open_label, label, NULL, NULL);
    e->open = 1;
    e->open_key = key;
    touch(e);
    return 0;
}

/* Back to where the step began, as if it had not. */
static void give_up(aed *e)
{
    unsigned *order;
    size_t n = e->nview;
    if (!e->open)
        return;
    order = view_ids(e);
    if (splice(e, 0, e->d.n, e->before.e, e->before_id, e->before.n) != 0) {
        free(order);
        return;
    }
    head_free(&e->head);
    e->head = e->before_head;
    memset(&e->before_head, 0, sizeof e->before_head);
    view_again(e, order, order != NULL ? n : 0);
    mark_ids(e, e->before_sel, e->nbefore_sel);
    clamp(e, e->before_cur, e->cur);
    e->rev = e->before_rev;
    /* the places are not worked out for what was copied before that */
    e->resolved = e->checked = 0;
    free(order);
    drop_before(e);
}

void aed_seal(aed *e)
{
    aed_step s;
    size_t a = 0, b = 0, n0 = e->before.n, n1 = e->d.n, i, bytes = 0;
    if (!e->open)
        return;
    while (a < n0 && a < n1 && e->before_id[a] == e->id[a] && ent_equal(&e->before.e[a], &e->d.e[a]))
        a++;
    while (b < n0 - a && b < n1 - a && e->before_id[n0 - 1u - b] == e->id[n1 - 1u - b] &&
           ent_equal(&e->before.e[n0 - 1u - b], &e->d.e[n1 - 1u - b]))
        b++;
    memset(&s, 0, sizeof s);
    if (a + b == n0 && a + b == n1 && head_equal(&e->before_head, &e->head)) {
        e->rev = e->before_rev; /* nothing came of it */
        e->resolved = e->checked = 0;
        drop_before(e);
        return;
    }
    memcpy(s.label, e->open_label, sizeof s.label);
    s.at = a;
    s.was_rev = e->before_rev;
    s.is_rev = e->rev;
    s.was_cur = e->before_cur;
    s.is_cur = cur_id(e);
    s.was_sel = e->before_sel;
    s.nwas_sel = e->nbefore_sel;
    e->before_sel = NULL;
    s.is_sel = marked_ids(e, &s.nis_sel);
    s.was = calloc(n0 - a - b + 1u, sizeof *s.was);
    s.is = calloc(n1 - a - b + 1u, sizeof *s.is);
    s.was_id = malloc((n0 - a - b + 1u) * sizeof *s.was_id);
    s.is_id = malloc((n1 - a - b + 1u) * sizeof *s.is_id);
    if (s.was == NULL || s.is == NULL || s.was_id == NULL || s.is_id == NULL || s.is_sel == NULL ||
        grow((void **)&e->past, &e->cappast, e->npast + 1u, sizeof *e->past) != 0)
        goto lost;
    for (i = a; i < n0 - b; i++) { /* moved over: before is not needed any more */
        s.was[s.nwas] = e->before.e[i];
        memset(&e->before.e[i], 0, sizeof e->before.e[i]);
        s.bytes += ent_bytes(&s.was[s.nwas]);
        s.was_id[s.nwas++] = e->before_id[i];
    }
    for (i = a; i < n1 - b; i++) {
        if (ent_copy(&s.is[s.nis], &e->d.e[i]) != 0)
            goto lost;
        s.bytes += ent_bytes(&s.is[s.nis]);
        s.is_id[s.nis++] = e->id[i];
    }
    if (!head_equal(&e->before_head, &e->head)) {
        s.was_head = malloc(sizeof *s.was_head);
        s.is_head = calloc(1, sizeof *s.is_head);
        if (s.was_head == NULL || s.is_head == NULL || head_copy(s.is_head, &e->head) != 0)
            goto lost;
        *s.was_head = e->before_head;
        memset(&e->before_head, 0, sizeof e->before_head);
        s.bytes += 2u * sizeof *s.was_head;
    }
    s.bytes += sizeof s + (s.nwas_sel + s.nis_sel) * sizeof *s.was_sel;
    drop_before(e);
    drop_future(e);
    e->past[e->npast++] = s;
    for (i = e->npast; i > 0; i--) {
        bytes += e->past[i - 1u].bytes;
        if (bytes > AED_UNDO_BYTES || e->npast - i + 1u > AED_UNDO_MAX)
            break;
    }
    if (i > 0) {
        size_t k;
        if (i == e->npast) /* one step larger than all that is kept: that one stays */
            i--;
        for (k = 0; k < i; k++)
            step_free(&e->past[k]);
        memmove(e->past, e->past + i, (e->npast - i) * sizeof *e->past);
        e->npast -= i;
    }
    return;
lost: /* no memory for the step: the change stays, what came before it cannot be undone */
    step_free(&s);
    drop_before(e);
    drop_future(e);
    while (e->npast > 0)
        step_free(&e->past[--e->npast]);
}

static void done(aed *e)
{
    touch(e);
    if (e->open_key == 0)
        aed_seal(e);
}

static int travel(aed *e, const aed_step *s, int back)
{
    const sbx_air_entry *to = back ? s->was : s->is;
    unsigned *order = view_ids(e);
    size_t n = e->nview, row = e->cur;
    aed_head h;
    int rc = -1;
    const aed_head *from = back ? s->was_head : s->is_head;
    memset(&h, 0, sizeof h);
    if (order == NULL || (from != NULL && head_copy(&h, from) != 0))
        goto out;
    if (splice(e, s->at, back ? s->nis : s->nwas, to, back ? s->was_id : s->is_id, back ? s->nwas : s->nis) != 0) {
        head_free(&h);
        goto out;
    }
    if (from != NULL) {
        head_free(&e->head);
        e->head = h;
    }
    view_again(e, order, n);
    mark_ids(e, back ? s->was_sel : s->is_sel, back ? s->nwas_sel : s->nis_sel);
    clamp(e, back ? s->was_cur : s->is_cur, row);
    e->rev = back ? s->was_rev : s->is_rev;
    e->resolved = e->checked = 0;
    put(e->last, sizeof e->last, s->label, NULL, NULL);
    e->drag = AED_D_NONE;
    rc = 0;
out:
    free(order);
    return rc;
}

int aed_undo(aed *e)
{
    if (e->drag == AED_D_MOVE || e->drag == AED_D_TURN)
        return aed_cancel(e) ? 0 : -1;
    aed_seal(e);
    if (e->npast == 0 || grow((void **)&e->future, &e->capfuture, e->nfuture + 1u, sizeof *e->future) != 0 ||
        travel(e, &e->past[e->npast - 1u], 1) != 0)
        return -1;
    e->future[e->nfuture++] = e->past[--e->npast];
    return 0;
}

int aed_redo(aed *e)
{
    aed_seal(e);
    if (e->nfuture == 0 || grow((void **)&e->past, &e->cappast, e->npast + 1u, sizeof *e->past) != 0 ||
        travel(e, &e->future[e->nfuture - 1u], 0) != 0)
        return -1;
    e->past[e->npast++] = e->future[--e->nfuture];
    return 0;
}

static int changed(const aed *e)
{
    size_t i;
    if (!e->open)
        return 0;
    if (e->before.n != e->d.n || !head_equal(&e->before_head, &e->head))
        return 1;
    for (i = 0; i < e->d.n; i++)
        if (e->before_id[i] != e->id[i] || !ent_equal(&e->before.e[i], &e->d.e[i]))
            return 1;
    return 0;
}

const char *aed_undo_label(const aed *e)
{
    if (changed(e))
        return e->open_label;
    return e->npast > 0 ? e->past[e->npast - 1u].label : NULL;
}

const char *aed_redo_label(const aed *e)
{
    return e->nfuture > 0 && !changed(e) ? e->future[e->nfuture - 1u].label : NULL;
}

/* ---- the document as a whole ---------------------------------------------------------------------- */

void aed_init(aed *e)
{
    memset(e, 0, sizeof *e);
    sbx_air_init(&e->d);
    sbx_air_init(&e->before);
    sbx_air_init(&e->clip);
    sbx_issues_init(&e->issues);
    e->rev = e->clock = e->saved = 1;
    e->next_id = 1;
    e->sort = -1;
    (void)room(e, 16);
    (void)view_room(e);
}

static void drop_all(aed *e)
{
    drop_before(e);
    drop_future(e);
    while (e->npast > 0)
        step_free(&e->past[--e->npast]);
}

void aed_free(aed *e)
{
    drop_all(e);
    sbx_air_free(&e->d);
    sbx_air_free(&e->clip);
    head_free(&e->head);
    sbx_issues_free(&e->issues);
    if (e->apt != NULL)
        sbx_apt_free(e->apt);
    free(e->apt);
    free(e->id);
    free(e->mark);
    free(e->view);
    free(e->past);
    free(e->future);
    free(e->clip_text);
    memset(e, 0, sizeof *e);
}

void aed_reset(aed *e, sbx_air *d, int saved)
{
    size_t i;
    drop_all(e);
    sbx_air_free(&e->d);
    head_free(&e->head);
    e->d = *d;
    sbx_air_init(d);
    memcpy(e->head.title, e->d.title, sizeof e->head.title);
    memcpy(e->head.airport, e->d.airport, sizeof e->head.airport);
    e->head.briefing = e->d.briefing;
    e->d.briefing = NULL;
    e->d.title[0] = e->d.airport[0] = '\0';
    if (e->d.own_airport != NULL) {
        if (e->apt != NULL)
            sbx_apt_free(e->apt);
        free(e->apt);
        e->apt = e->d.own_airport;
        e->d.own_airport = NULL;
        e->head.embed = 1;
        e->apt_gen++;
        if (e->head.airport[0] == '\0')
            memcpy(e->head.airport, e->apt->icao, sizeof e->head.airport);
    }
    if (room(e, e->d.n + 1u) != 0 || view_room(e) != 0) { /* no memory: an empty one */
        sbx_air_free(&e->d);
        sbx_air_init(&e->d);
    }
    for (i = 0; i < e->d.n; i++) {
        e->id[i] = e->next_id++;
        e->mark[i] = 0;
    }
    e->nmark = 0;
    e->sort = -1;
    e->cur = 0;
    e->col = AED_C_CALLSIGN;
    e->anchor = 0;
    view_again(e, NULL, 0);
    touch(e);
    e->saved = saved ? e->rev : 0;
    e->saved_gen = e->apt_gen;
    e->last[0] = '\0';
    e->drag = AED_D_NONE;
}

int aed_set_airport(aed *e, const sbx_apt *a)
{
    sbx_apt *n = NULL;
    if (a != NULL) {
        n = malloc(sizeof *n);
        if (n == NULL || sbx_apt_copy(n, a) != 0) {
            free(n);
            return -1;
        }
    }
    if (e->apt != NULL)
        sbx_apt_free(e->apt);
    free(e->apt);
    e->apt = n;
    e->apt_gen++;
    if (n != NULL && e->head.airport[0] == '\0' && e->d.n == 0 && e->npast == 0 && !e->open)
        memcpy(e->head.airport, n->icao, sizeof e->head.airport); /* a new scenario is for it */
    return 0;
}

int aed_document(const aed *e, sbx_air *out)
{
    if (sbx_air_copy(out, &e->d) != 0)
        return -1;
    memcpy(out->title, e->head.title, sizeof out->title);
    memcpy(out->airport, e->head.airport, sizeof out->airport);
    if (e->head.briefing != NULL && (out->briefing = dup(e->head.briefing)) == NULL)
        goto fail;
    if (e->head.embed && e->apt != NULL) {
        out->own_airport = malloc(sizeof *out->own_airport);
        if (out->own_airport == NULL)
            goto fail;
        if (sbx_apt_copy(out->own_airport, e->apt) != 0) {
            free(out->own_airport);
            out->own_airport = NULL;
            goto fail;
        }
    }
    return 0;
fail:
    sbx_air_free(out);
    return -1;
}

int aed_dirty(const aed *e)
{
    if (e->head.embed && e->apt_gen != e->saved_gen)
        return 1;
    if (e->rev == e->saved)
        return 0;
    return !(e->open && e->before_rev == e->saved && !changed(e));
}

int aed_changes(const aed *e)
{
    size_t i;
    int open = e->open && changed(e);
    if (!aed_dirty(e))
        return 0;
    if (e->head.embed && e->apt_gen != e->saved_gen)
        return -1;
    if (open && e->before_rev == e->saved)
        return 1;
    for (i = e->npast; i > 0; i--)
        if (e->past[i - 1u].was_rev == e->saved)
            return (int)(e->npast - i + 1u) + open;
    for (i = e->nfuture; i > 0; i--)
        if (e->future[i - 1u].is_rev == e->saved)
            return (int)(e->nfuture - i + 1u);
    return -1;
}

void aed_mark_saved(aed *e)
{
    aed_seal(e);
    e->saved = e->rev;
    e->saved_gen = e->apt_gen;
}

int aed_blank(const aed *e) { return e->d.n == 0 && e->npast == 0 && e->nfuture == 0 && !changed(e); }
size_t aed_count(const aed *e) { return sbx_air_count(&e->d); }

int aed_set_head(aed *e, aed_field f, const char *text, char *why, size_t cap)
{
    const char *what = f == AED_F_TITLE ? T(gui_scenario_undo_title) : f == AED_F_AIRPORT ? T(gui_scenario_undo_airport) : T(gui_scenario_undo_briefing);
    char z[sizeof e->head.title], *b = NULL;
    if (f == AED_F_TITLE && tidy(text, z, sizeof z, 0) != 0)
        return refuse_with(why, cap, TN(gui_scenario_why_characters, SBX_TITLE_MAX), (int)SBX_TITLE_MAX);
    if (f == AED_F_AIRPORT) {
        size_t i;
        if (tidy(text, z, sizeof e->head.airport, 1) != 0)
            return refuse(why, cap, T(gui_scenario_why_airport_code));
        for (i = 0; z[i]; i++)
            if (!is_alnum(z[i]))
                return refuse(why, cap, T(gui_scenario_why_airport_code));
    }
    if (f == AED_F_BRIEFING) { /* as a file has it: no blanks at the end of a line, nothing that cannot be seen */
        size_t i, n = 0;
        b = dup(text);
        if (b == NULL)
            return refuse(why, cap, T(gui_scenario_why_no_memory));
        for (i = 0; b[i]; i++) {
            while (b[i] == '\n' && n > 0 && b[n - 1u] == ' ')
                n--;
            if (((unsigned char)b[i] >= ' ' && b[i] != 0x7F) || b[i] == '\n')
                b[n++] = b[i];
        }
        while (n > 0 && (b[n - 1u] == ' ' || b[n - 1u] == '\n'))
            n--;
        b[n] = '\0';
        if (n == 0) {
            free(b);
            b = NULL;
        }
    }
    if (begin(e, what, K_HEAD + (unsigned)f) != 0) {
        free(b);
        return refuse(why, cap, T(gui_scenario_why_no_memory));
    }
    if (f == AED_F_TITLE)
        put(e->head.title, sizeof e->head.title, z, NULL, NULL);
    else if (f == AED_F_AIRPORT)
        put(e->head.airport, sizeof e->head.airport, z, NULL, NULL);
    else {
        free(e->head.briefing);
        e->head.briefing = b;
    }
    done(e);
    return 0;
}

int aed_set_embed(aed *e, int on)
{
    if ((on != 0) == (e->head.embed != 0))
        return 0;
    if (begin(e, on ? T(gui_scenario_undo_airport_in) : T(gui_scenario_undo_airport_out), 0) != 0)
        return -1;
    e->head.embed = on != 0;
    done(e);
    return 0;
}

/* ---- cursor and selection -------------------------------------------------------------------------- */

static void marks_none(aed *e)
{
    if (e->nmark > 0)
        memset(e->mark, 0, e->d.n);
    e->nmark = 0;
}

static void mark_one(aed *e, size_t entry, int on)
{
    if ((e->mark[entry] != 0) == (on != 0))
        return;
    e->mark[entry] = on != 0;
    e->nmark = on ? e->nmark + 1u : e->nmark - 1u;
}

void aed_go(aed *e, size_t row, int col, int extend)
{
    if (e->nview == 0) {
        e->cur = 0;
        return;
    }
    if (extend && (e->anchor == 0 || aed_find_id(e, e->anchor) >= e->nview))
        e->anchor = cur_id(e);
    e->cur = row < e->nview ? row : e->nview - 1u;
    if (col >= 0 && col < AED_COLS)
        e->col = col;
    marks_none(e);
    if (extend) {
        size_t a = aed_find_id(e, e->anchor), b = e->cur, i;
        if (a > b) {
            i = a;
            a = b;
            b = i;
        }
        for (i = a; i <= b && i < e->nview; i++)
            mark_one(e, e->view[i], 1);
    } else {
        e->anchor = cur_id(e);
    }
}

void aed_step_by(aed *e, long rows, int cols, int extend)
{
    long r = (long)e->cur + rows;
    int c = e->col + cols;
    if (e->nview == 0)
        return;
    r = r < 0 ? 0 : r >= (long)e->nview ? (long)e->nview - 1 : r;
    c = c < 0 ? 0 : c >= AED_COLS ? AED_COLS - 1 : c;
    aed_go(e, (size_t)r, c, extend);
}

void aed_mark(aed *e, size_t row, int on)
{
    if (row >= e->nview)
        return;
    mark_one(e, e->view[row], on);
    if (on) {
        e->cur = row;
        e->anchor = cur_id(e);
    }
}

int aed_marked(const aed *e, size_t row) { return row < e->nview && e->mark[e->view[row]]; }

void aed_mark_all(aed *e)
{
    size_t i;
    marks_none(e);
    for (i = 0; i < e->nview; i++)
        mark_one(e, e->view[i], 1);
}

void aed_mark_none(aed *e) { marks_none(e); }

static int contains(const char *hay, const char *needle)
{
    size_t i, k;
    for (i = 0; hay[i]; i++) {
        for (k = 0; needle[k] && up(hay[i + k]) == up(needle[k]); k++)
            ;
        if (needle[k] == '\0')
            return 1;
    }
    return 0;
}

int aed_search(aed *e, const char *text, int back)
{
    char z[AED_CELL];
    size_t i;
    int c;
    if (e->nview == 0 || text[0] == '\0')
        return 0;
    for (i = 1; i <= e->nview; i++) {
        size_t r = back ? (e->cur + e->nview - i % e->nview) % e->nview : (e->cur + i) % e->nview;
        for (c = 0; c < AED_COLS; c++) {
            aed_get(e, r, (aed_col)c, z, sizeof z);
            if (contains(z, text)) {
                aed_go(e, r, aed_aircraft(e, r) != NULL ? c : e->col, 0);
                return 1;
            }
            if (aed_aircraft(e, r) == NULL)
                break;
        }
    }
    return 0;
}

/* ---- cells ------------------------------------------------------------------------------------------ */

const char *aed_col_name(aed_col c)
{
    static const text_ref n[AED_COLS] = {
        TR(gui_scenario_col_callsign), TR(gui_scenario_col_type), TR(gui_scenario_col_place), TR(gui_scenario_col_rules),
        TR(gui_scenario_col_from), TR(gui_scenario_col_to), TR(gui_scenario_col_cruise), TR(gui_scenario_col_route),
        TR(gui_scenario_col_squawk), TR(gui_scenario_col_after), TR(gui_scenario_col_commands), TR(gui_scenario_col_remarks),
        TR(gui_scenario_col_transponder), TR(gui_scenario_col_engine), TR(gui_scenario_col_note)};
    return c < AED_COLS ? text_get(text_lang_now, n[c]) : "";
}

int aed_parse_time(const char *text, int *seconds)
{
    char z[24];
    int m = 0, s = 0;
    size_t n;
    char *colon;
    if (tidy(text, z, sizeof z, 0) != 0)
        return -1;
    n = strlen(z);
    if (n == 0) {
        *seconds = 0;
        return 0;
    }
    colon = strchr(z, ':');
    if (colon != NULL) {
        if (slice_to_int(slice_make(z, (size_t)(colon - z)), 0, 1439, &m) != 0 ||
            slice_to_int(slice_cstr(colon + 1), 0, 59, &s) != 0)
            return -1;
        *seconds = 60 * m + s;
        return 0;
    }
    while (n > 0 && !is_digit(z[n - 1u]))
        n--;
    if (slice_to_int(slice_make(z, n), 0, 86399, &s) != 0)
        return -1;
    while (z[n] == ' ')
        n++;
    if (z[n] == '\0' || same(z + n, "s") || same(z + n, "sec")) {
        *seconds = s;
        return 0;
    }
    if ((!same(z + n, "m") && !same(z + n, "min")) || s > 1439)
        return -1;
    *seconds = 60 * s;
    return 0;
}

void aed_put_time(int seconds, char *out, size_t cap)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    if (seconds <= 0)
        return;
    gm_str_u64(&s, (uint64_t)(seconds / 60));
    gm_str_putc(&s, ':');
    gm_str_zpad(&s, (uint64_t)(seconds % 60), 2);
}

void aed_put_place(const sbx_acdef *d, char *out, size_t cap)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    switch (d->at) {
    case SBX_AT_PARKING: gm_str_puts(&s, d->at_name); return;
    case SBX_AT_FINAL:
        gm_str_puts(&s, "final ");
        gm_str_puts(&s, d->at_name);
        gm_str_putc(&s, ' ');
        put_num(&s, d->at_nm, 2);
        gm_str_puts(&s, " NM");
        break;
    case SBX_AT_RADIAL:
        gm_str_puts(&s, "radial ");
        put_num(&s, d->at_bearing, 1);
        gm_str_putc(&s, ' ');
        put_num(&s, d->at_nm, 2);
        gm_str_puts(&s, " NM");
        break;
    case SBX_AT_FIX:
        gm_str_puts(&s, "fix ");
        gm_str_puts(&s, d->at_name);
        if (d->at_nm > 0.0) {
            gm_str_putc(&s, ' ');
            put_num(&s, d->at_nm, 2);
            gm_str_puts(&s, " NM");
        } else if (d->at_nm < 0.0) { /* behind it */
            gm_str_putc(&s, '+');
            put_num(&s, -d->at_nm, 2);
        }
        break;
    case SBX_AT_ROUTE:
        gm_str_puts(&s, "route ");
        put_num(&s, d->at_nm, 2);
        gm_str_putc(&s, '%');
        break;
    default:
        gm_str_fixed(&s, d->pos.lat, 5);
        gm_str_putc(&s, ' ');
        gm_str_fixed(&s, d->pos.lon, 5);
        break;
    }
    if (d->at == SBX_AT_POSITION ? !sbx_acdef_unsaid(d, SBX_AC_UNSAID_ALT) : d->have_alt) {
        gm_str_putc(&s, ' ');
        put_num(&s, d->alt_ft, 1);
        gm_str_puts(&s, " ft");
    }
    if (d->at == SBX_AT_POSITION ? !sbx_acdef_unsaid(d, SBX_AC_UNSAID_SPEED) : d->have_speed) {
        gm_str_putc(&s, ' ');
        put_num(&s, d->speed_kt, 1);
        gm_str_puts(&s, " kt");
    }
    if (d->at == SBX_AT_POSITION) {
        gm_str_putc(&s, ' ');
        put_num(&s, d->heading, 1);
        gm_str_puts(&s, "\xc2\xb0");
    }
}

/* A number with what it is of, from a list with blanks: "8", "8nm", "8 NM". */
typedef struct {
    double v;
    char unit;  /* 'n' 'f' 'k' 'd', 0: not said */
    char dot;   /* "3.000": three thousand to some, three to others */
} amount;

/* A number as people write it: 3000, 3,000 and 53.42; not 53,42. */
static int figure(const char *z, size_t n, amount *out)
{
    char q[32];
    size_t i, k = 0, group = 0, first = 0, dot = 0;
    int commas = 0;
    for (i = 0; i < n; i++) {
        if (z[i] == ',') {
            if (dot || (commas ? group != 3 : group < 1 || group > 3))
                return -1;
            commas++;
            group = 0;
            continue;
        }
        if (k + 1u >= sizeof q)
            return -1;
        if (z[i] == '.') {
            if (dot || (commas && group != 3))
                return -1;
            dot = i + 1u;
            first = group;
        } else if (is_digit(z[i])) {
            group++;
        }
        q[k++] = z[i];
    }
    if (commas && !dot && group != 3)
        return -1;
    out->dot = !commas && dot && n - dot == 3u && first > 0;
    return slice_to_double(slice_make(q, k), &out->v);
}

static int amounts(const char *z, amount *out, int most)
{
    int n = 0;
    while (*z) {
        size_t k = 0;
        char unit = 0;
        while (*z == ' ' || *z == ',')
            z++;
        if (*z == '\0')
            break;
        while (is_digit(z[k]) || z[k] == '.' || (k == 0 && z[k] == '-') || (k > 0 && z[k] == ',' && is_digit(z[k + 1u])))
            k++;
        if (up(z[k]) == 'N' && up(z[k + 1u]) == 'M')
            unit = 'n';
        else if (up(z[k]) == 'F' && up(z[k + 1u]) == 'T')
            unit = 'f';
        else if (up(z[k]) == 'K' && up(z[k + 1u]) == 'T')
            unit = 'k';
        else if (z[k] == '\xc2' && z[k + 1u] == '\xb0')
            unit = 'd';
        if (k == 0) { /* a unit by itself belongs to the number before it */
            if (unit == 0 || n == 0 || out[n - 1].unit != 0)
                return -1;
            out[n - 1].unit = unit;
        } else {
            if (n >= most || figure(z, k, &out[n]) != 0)
                return -1;
            out[n++].unit = unit;
        }
        z += k + (unit ? 2u : 0u);
        if (*z != '\0' && *z != ' ' && *z != ',')
            return -1;
    }
    return n;
}

/* The next amount that is of that unit or does not say, taken out of the list. */
static int take(amount *v, int *n, char unit, double *out)
{
    int i, k;
    for (i = 0; i < *n; i++)
        if (v[i].unit == unit || v[i].unit == 0) {
            *out = v[i].v;
            for (k = i + 1; k < *n; k++)
                v[k - 1] = v[k];
            (*n)--;
            return 1;
        }
    return 0;
}

/* A height above sea level: none is far below this airport, or below the sea when it is not known. */
static int height_ok(const aed *e, const amount *a, char *why, size_t cap)
{
    double least = e->apt == NULL ? -1500.0 : e->apt->field_ft < 50.0 ? floor(e->apt->field_ft) - 50.0 : 0.0;
    char z[40], large[40];
    gm_str s;
    if (a->dot) {
        gm_str_init(&s, z, sizeof z);
        gm_str_fixed(&s, a->v, 0);
        gm_str_init(&s, large, sizeof large);
        gm_str_fixed(&s, a->v * 1000.0, 0);
        return refuse_with(why, cap, T(gui_scenario_why_point), z, large);
    }
    if (a->v >= least && a->v <= 60000.0)
        return 0;
    gm_str_init(&s, z, sizeof z);
    gm_str_fixed(&s, least, 0);
    return refuse_with(why, cap, T(gui_scenario_why_altitude_range), z, 60000);
}

int aed_parse_alt(const aed *e, const char *text, double *ft, char *why, size_t cap)
{
    char z[40];
    const char *p = z;
    amount a[2];
    int level;
    if (tidy(text, z, sizeof z, 1) != 0)
        return refuse(why, cap, T(gui_scenario_why_altitude));
    level = p[0] == 'F' && p[1] == 'L';
    p += level ? 2 : 0;
    if (amounts(p, a, 2) != 1 || (a[0].unit != 0 && (level || a[0].unit != 'f')) || (level && (a[0].dot || a[0].v < 0.0)))
        return refuse(why, cap, T(gui_scenario_why_altitude));
    a[0].v *= level ? 100.0 : 1.0;
    if (height_ok(e, &a[0], why, cap) != 0)
        return -1;
    *ft = a[0].v;
    return 0;
}

/* The altitude and speed that were typed; the others are worked out. */
static int given(const aed *e, sbx_acdef *d, amount *v, int *n, char *why, size_t cap)
{
    double x;
    int i;
    for (i = 0; i < *n && v[i].unit != 'f' && v[i].unit != 0; i++) {}
    if (i < *n && height_ok(e, &v[i], why, cap) != 0)
        return -1;
    d->have_alt = take(v, n, 'f', &x);
    if (d->have_alt)
        d->alt_ft = x;
    d->have_speed = take(v, n, 'k', &x);
    if (d->have_speed && !(x >= 0.0 && x <= 700.0))
        return refuse(why, cap, T(gui_scenario_why_speed));
    if (d->have_speed)
        d->speed_kt = x;
    return *n == 0 ? 0 : refuse(why, cap, T(gui_scenario_why_place));
}

/* "53,42 -6,27": it was meant as coordinates. */
static int like_coordinates(const char *z)
{
    size_t i;
    for (i = 1; z[0] && z[i]; i++)
        if ((z[i] == ',' || z[i] == '.') && is_digit(z[i - 1u]) && is_digit(z[i + 1u]))
            return 1;
    return 0;
}

/* On its route, in the words of `add`: "LUMIX-20", "LUMIX+5", "40%". 0: these are none. */
static int way_place(const char *word, sbx_acdef *d)
{
    char z[SBA_PLACE], name[12];
    double nm;
    if (!sba_place_read(word, z) || !sba_place_parts(z, name, &nm))
        return 0;
    d->at = name[0] != '\0' ? SBX_AT_FIX : SBX_AT_ROUTE;
    put(d->at_name, sizeof d->at_name, name, NULL, NULL);
    d->at_nm = name[0] == '\0' ? nm : nm > 0.0 || nm < 0.0 ? -nm : 0.0;
    d->at_bearing = 0.0;
    d->resolved = 0;
    return 1;
}

int aed_parse_place(const aed *e, const char *text, sbx_acdef *d, char *why, size_t cap)
{
    char z[AED_CELL], first[SBX_NAME_MAX + 1], *rest;
    amount v[8];
    size_t k = 0;
    int n, end = 0;
    double a = 0.0, b = 0.0;
    if (tidy(text, z, sizeof z, 0) != 0 || z[0] == '\0')
        return refuse(why, cap, T(gui_scenario_why_place));
    while (z[k] && z[k] != ' ')
        k++;
    rest = z + k;
    while (*rest == ' ')
        rest++;
    if (k < sizeof first) {
        memcpy(first, z, k);
        first[k] = '\0';
    } else {
        first[0] = '\0';
    }
    if ((same(first, "stand") || same(first, "parking") || same(first, "gate")) && *rest)
        put(first, sizeof first, rest, NULL, NULL), rest = z + strlen(z);
    else if (same(first, "final")) {
        k = 0;
        while (rest[k] && rest[k] != ' ')
            k++;
        if (k == 0 || k >= sizeof first)
            return refuse(why, cap, T(gui_scenario_why_place));
        memcpy(first, rest, k);
        first[k] = '\0';
        rest += k;
        goto final;
    } else if (same(first, "route") || (same(first, "fix") && rest[strcspn(rest, " +-%")] > ' ') ||
               (strpbrk(first, "+-%") != NULL && strchr("+-", first[0]) == NULL &&
                (e->apt != NULL ? sbx_apt_find(e->apt, SBX_PARKING, first, NULL) < 0 : first[strlen(first) - 1u] == '%') && way_place(first, d))) {
        char *more = same(first, "route") || same(first, "fix") ? rest : z;
        k = strcspn(more, " ");
        if (k == 0 || k >= sizeof first)
            return refuse(why, cap, T(gui_scenario_why_place));
        memcpy(first, more, k);
        first[k] = '\0';
        n = amounts(more + k, v, 8);
        if (n < 0 || !way_place(first, d))
            return refuse(why, cap, T(gui_scenario_why_place));
        return given(e, d, v, &n, why, cap);
    } else if (same(first, "fix")) { /* of the navigation data: whether there is one is only known in a session */
        k = 0;
        while (rest[k] && rest[k] != ' ')
            k++;
        n = amounts(rest + k, v, 8);
        if (k == 0 || k >= sizeof first || n < 0)
            return refuse(why, cap, T(gui_scenario_why_place));
        if (take(v, &n, 'n', &b) && !(b > 0.0 && b <= 500.0))
            return refuse(why, cap, T(gui_scenario_why_far));
        if (given(e, d, v, &n, why, cap) != 0)
            return -1;
        d->at = SBX_AT_FIX;
        for (n = 0; (size_t)n < k; n++)
            d->at_name[n] = up(rest[n]);
        d->at_name[k] = '\0';
        d->at_nm = b;
        d->at_bearing = 0.0;
        d->resolved = 0;
        return 0;
    } else if (same(first, "radial")) {
        n = amounts(rest, v, 8);
        if (n < 2 || !take(v, &n, 'd', &a) || !take(v, &n, 'n', &b))
            return refuse(why, cap, T(gui_scenario_why_place));
        if (!(a >= 0.0 && a <= 360.0) || !(b > 0.0 && b <= 250.0))
            return refuse(why, cap, T(gui_scenario_why_radial));
        if (given(e, d, v, &n, why, cap) != 0)
            return -1;
        d->at = SBX_AT_RADIAL;
        d->at_name[0] = '\0';
        d->at_bearing = a;
        d->at_nm = b;
        d->resolved = 0;
        if (e->apt != NULL && !d->have_alt) {
            int hs = d->have_speed;
            double kt = d->speed_kt;
            if (sbx_place_radial(d, e->apt, a, b, e->apt->pattern_ft, text_lang_now, why, cap) != 0)
                return -1;
            d->have_alt = 1;
            d->have_speed = hs;
            if (hs)
                d->speed_kt = kt;
        }
        return 0;
    }
    if (*rest == '\0' && first[0]) {
        int s = e->apt != NULL ? sbx_apt_find(e->apt, SBX_PARKING, first, NULL) : -1;
        if (s < 0 && (e->apt != NULL || !sbx_name_ok(SBX_PARKING, first, 0)))
            return e->apt != NULL ? refuse_with(why, cap, T(gui_scenario_why_no_stand), first)
                                  : refuse(why, cap, T(gui_scenario_why_place));
        d->at = SBX_AT_PARKING;
        put(d->at_name, sizeof d->at_name, s >= 0 ? e->apt->s[s].name : first, NULL, NULL);
        d->have_alt = d->have_speed = d->resolved = 0;
        d->at_nm = d->at_bearing = 0.0;
        return 0;
    }
    {
        /* coordinates, then altitude, speed and heading */
        sbx_pt p;
        size_t cut = strlen(z), i, spaces = 0;
        for (i = 0; z[i]; i++) /* the longest beginning that is a place: at most four words */
            if (z[i] == ' ' && z[i + 1u] != ' ' && ++spaces > 4u)
                break;
        cut = i;
        while (cut > 0) {
            char c = z[cut];
            z[cut] = '\0';
            i = (size_t)(ape_parse_pt(z, &p) == 0);
            z[cut] = c;
            if (i)
                break;
            do
                cut--;
            while (cut > 0 && z[cut] != ' ');
        }
        if (cut > 0) {
            int m;
            n = amounts(z + cut, v, 8);
            /* one more without a unit could be anything ("53,42 -6,27"), but behind both others it is the heading */
            for (m = 0; m < n && (v[m].unit != 0 || (m == 2 && n == 3 && v[0].unit + v[1].unit == 'f' + 'k')); m++) {}
            if (n < 0 || m < n)
                return refuse(why, cap, T(gui_scenario_why_coordinates));
            d->at = SBX_AT_POSITION;
            d->at_name[0] = '\0';
            d->at_nm = d->at_bearing = 0.0;
            d->have_alt = d->have_speed = 0;
            d->pos = p;
            d->resolved = 1;
            if (take(v, &n, 'd', &a)) {
                if (!(a >= 0.0 && a <= 360.0))
                    return refuse(why, cap, T(gui_scenario_why_heading));
                d->heading = a > 0.0 ? a : 360.0;
            }
            if (given(e, d, v, &n, why, cap) != 0)
                return -1;
            d->unsaid &= ~(SBX_AC_UNSAID_ALT | SBX_AC_UNSAID_SPEED);
            if (!d->have_alt) {
                d->alt_ft = e->apt != NULL ? e->apt->field_ft : 0.0;
                sbx_acdef_leave_open(d, SBX_AC_UNSAID_ALT);
            }
            if (!d->have_speed) {
                d->speed_kt = 0.0;
                sbx_acdef_leave_open(d, SBX_AC_UNSAID_SPEED);
            }
            d->have_alt = d->have_speed = 0;
            return 0;
        }
    }
    if (e->apt == NULL || sbx_apt_find(e->apt, SBX_RUNWAY, first, &end) < 0)
        return refuse(why, cap, like_coordinates(z) ? T(gui_scenario_why_coordinates) : T(gui_scenario_why_place));
final:
    n = amounts(rest, v, 8);
    if (n < 1 || !take(v, &n, 'n', &b))
        return refuse(why, cap, T(gui_scenario_why_place));
    if (!(b >= 0.1 && b <= 100.0))
        return refuse(why, cap, T(gui_scenario_why_distance));
    if (given(e, d, v, &n, why, cap) != 0)
        return -1;
    {
        int s = e->apt != NULL ? sbx_apt_find(e->apt, SBX_RUNWAY, first, &end) : -1;
        if (s < 0 && (e->apt != NULL || !sbx_name_ok(SBX_RUNWAY, first, 0)))
            return refuse_with(why, cap, T(gui_scenario_why_no_runway), first);
        d->at = SBX_AT_FINAL;
        put(d->at_name, sizeof d->at_name, s < 0 ? first : end ? e->apt->s[s].name2 : e->apt->s[s].name, NULL, NULL);
        d->at_nm = b;
        d->at_bearing = 0.0;
        d->resolved = 0;
    }
    return 0;
}

/* Commands with ';' between, as they are typed anywhere else. */
static void put_commands(const sbx_acdef *d, char *out, size_t cap)
{
    gm_str s;
    size_t i;
    gm_str_init(&s, out, cap);
    for (i = 0; i < d->ncmd; i++) {
        if (i > 0)
            gm_str_puts(&s, "; ");
        gm_str_puts(&s, d->cmd[i]);
    }
}

static const char *rules_name(char r) { return r == 'I' ? "IFR" : r == 'V' ? "VFR" : r == 'D' ? "DVFR" : r == 'S' ? "SVFR" : ""; }
static const char *engine_name(char c)
{
    return c == 'J' ? T(gui_scenario_cell_jet) : c == 'T' ? T(gui_scenario_cell_turboprop) : c == 'P' ? T(gui_scenario_cell_piston)
           : c == 'H' ? T(gui_scenario_cell_helicopter) : "";
}

/* What a cell shows, or is suggested for it, typed in it (or pasted): the same again, in every language. */
static int is_word(const char *z, const char *shown, const char *suggested) { return same(z, shown) || same(z, suggested); }

static char engine_typed(const char *z)
{
    return is_word(z, T(gui_scenario_cell_jet), T(gui_scenario_suggest_jet)) ? 'J'
           : is_word(z, T(gui_scenario_cell_turboprop), T(gui_scenario_suggest_turboprop)) ? 'T'
           : is_word(z, T(gui_scenario_cell_piston), T(gui_scenario_suggest_piston)) ? 'P'
           : is_word(z, T(gui_scenario_cell_helicopter), T(gui_scenario_suggest_helicopter)) ? 'H'
           : z[0] != '\0' && strchr("PTJH", z[0]) != NULL ? z[0] : '\0';
}

static char mode_typed(const char *z)
{
    return is_word(z, T(gui_scenario_cell_normal), T(gui_scenario_suggest_normal)) ? 'N'
           : is_word(z, T(gui_scenario_cell_standby), T(gui_scenario_suggest_standby)) ? 'S'
           : same(z, "N") || same(z, "NORMAL") || same(z, "ON") ? 'N'
           : same(z, "S") || same(z, "STANDBY") || same(z, "SBY") ? 'S' : '\0';
}

void aed_get(const aed *e, size_t row, aed_col c, char *out, size_t cap)
{
    const sbx_air_entry *x = aed_row(e, row);
    const sbx_acdef *d;
    gm_str s;
    gm_str_init(&s, out, cap);
    if (x == NULL)
        return;
    if (!x->is_ac) {
        put(out, cap, or_empty(x->text), NULL, NULL);
        return;
    }
    d = &x->ac;
    switch (c) {
    case AED_C_CALLSIGN: gm_str_puts(&s, d->callsign); break;
    case AED_C_TYPE: gm_str_puts(&s, d->type); break;
    case AED_C_PLACE: aed_put_place(d, out, cap); break;
    case AED_C_RULES: gm_str_puts(&s, rules_name(d->rules)); break;
    case AED_C_DEP: gm_str_puts(&s, d->dep); break;
    case AED_C_ARR: gm_str_puts(&s, d->arr); break;
    case AED_C_CRUISE:
        if (d->cruise_ft >= 18000 && d->cruise_ft % 100 == 0) {
            gm_str_puts(&s, "FL");
            gm_str_u64(&s, (uint64_t)(d->cruise_ft / 100));
        } else if (d->cruise_ft > 0) {
            gm_str_i64(&s, d->cruise_ft);
        }
        break;
    case AED_C_ROUTE: gm_str_puts(&s, d->route); break;
    case AED_C_SQUAWK: gm_str_zpad(&s, (uint64_t)(d->squawk < 0 ? 0 : d->squawk), 4); break;
    case AED_C_AFTER: aed_put_time(d->delay_s, out, cap); break;
    case AED_C_DO: put_commands(d, out, cap); break;
    case AED_C_REMARKS: gm_str_puts(&s, d->remarks); break;
    case AED_C_XPDR: gm_str_puts(&s, d->mode == 'S' ? T(gui_scenario_cell_standby) : T(gui_scenario_cell_normal)); break;
    case AED_C_ENGINE: gm_str_puts(&s, engine_name(d->engine)); break;
    case AED_C_NOTE: gm_str_puts(&s, d->note); break;
    default: break;
    }
}

static int text_cell(const char *text, char *out, size_t cap, int caps, char *why, size_t wcap)
{
    if (tidy(text, out, cap, caps) == 0) {
        if (strchr(out, ':') == NULL)
            return 0;
        return refuse(why, wcap, T(gui_scenario_why_colon));
    }
    return refuse_with(why, wcap, TN(gui_scenario_why_characters, cap - 1u), (int)(cap - 1u));
}

int aed_fits(const aed *e, size_t row, aed_col c)
{
    const sbx_acdef *d = aed_aircraft(e, row);
    size_t i, n = 0;
    for (i = 0; c == AED_C_DO && d != NULL && i < d->ncmd; i++)
        n += strlen(d->cmd[i]) + 2u;
    return n < AED_CELL;
}

static int set_commands(sbx_acdef *d, const char *text, char *why, size_t cap)
{
    char one[SBX_LINE_MAX + 1], all[AED_CELL];
    const char *p = all;
    size_t n = 0;
    if (tidy(text, all, sizeof all, 0) != 0)
        return refuse(why, cap, T(gui_scenario_why_commands_too_long));
    while (d->ncmd > 0)
        sbx_acdef_remove_cmd(d, d->ncmd - 1u);
    while (p != NULL && *p) {
        p = sbx_cmd_split(p, one, sizeof one);
        if (one[0] == '\0')
            continue;
        if (++n > SBX_AIR_MAX_DO)
            return refuse_with(why, cap, T(gui_scenario_why_commands), (int)SBX_AIR_MAX_DO);
        if (sbx_acdef_add_cmd(d, one) != 0)
            return refuse(why, cap, T(gui_scenario_why_no_memory));
    }
    return 0;
}

/* Is there a type of that name? Then its engine is known. */
static void engine_of_type(sbx_acdef *d)
{
    const sbx_type *t = sbx_type_find(d->type);
    if (t != NULL)
        d->engine = t->engine;
}

static long callsign_at(const aed *e, const char *callsign, size_t except)
{
    size_t i;
    for (i = 0; i < e->d.n; i++)
        if (i != except && e->d.e[i].is_ac && same(e->d.e[i].ac.callsign, callsign))
            return (long)i;
    return -1;
}

static int callsign_ok(const char *z)
{
    size_t n = strlen(z), i;
    for (i = 0; i < n; i++)
        if (!is_alnum(z[i]) && z[i] != '-' && z[i] != '_')
            return 0;
    return n >= 2 && n <= SBX_CALLSIGN_MAX;
}

/* A cell's text into the definition. 0, or -1 and why; d may be half changed then. */
static int cell(const aed *e, size_t entry, aed_col c, const char *text, sbx_acdef *d, char *why, size_t cap)
{
    char z[AED_CELL];
    int v = 0;
    size_t i;
    switch (c) {
    case AED_C_CALLSIGN:
        if (tidy(text, z, sizeof z, 1) != 0 || !callsign_ok(z))
            return refuse(why, cap, T(gui_scenario_why_callsign));
        if (callsign_at(e, z, entry) >= 0)
            return refuse_with(why, cap, T(gui_scenario_why_callsign_taken), z);
        put(d->callsign, sizeof d->callsign, z, NULL, NULL);
        return 0;
    case AED_C_TYPE:
        if (tidy(text, z, SBX_TYPE_MAX + 1u, 1) != 0 || strlen(z) < 2)
            return refuse(why, cap, T(gui_scenario_why_type));
        for (i = 0; z[i]; i++)
            if (!is_alnum(z[i]) && z[i] != '/' && z[i] != '-')
                return refuse(why, cap, T(gui_scenario_why_type));
        put(d->type, sizeof d->type, z, NULL, NULL);
        d->unsaid &= ~SBX_AC_UNSAID_TYPE;
        engine_of_type(d);
        if (entry >= e->d.n || (e->fresh != 0 && e->id[entry] == e->fresh))
            d->rules = d->engine == 'J' || d->engine == 'T' ? 'I' : 'V'; /* as the server does */
        return 0;
    case AED_C_PLACE: return aed_parse_place(e, text, d, why, cap);
    case AED_C_RULES:
        if (tidy(text, z, sizeof z, 1) != 0 || (!same(z, "IFR") && !same(z, "VFR") && !same(z, "DVFR") &&
                                                !same(z, "SVFR") && (strlen(z) != 1 || strchr("IVDS", z[0]) == NULL)))
            return refuse(why, cap, T(gui_scenario_why_rules));
        d->rules = z[0];
        d->unsaid &= ~SBX_AC_UNSAID_RULES;
        return 0;
    case AED_C_DEP:
    case AED_C_ARR:
        if (tidy(text, z, 5, 1) != 0)
            return refuse(why, cap, T(gui_scenario_why_airport));
        for (i = 0; z[i]; i++)
            if (!is_alnum(z[i]))
                return refuse(why, cap, T(gui_scenario_why_airport));
        put(c == AED_C_DEP ? d->dep : d->arr, sizeof d->dep, z, NULL, NULL);
        return 0;
    case AED_C_CRUISE: {
        const char *p = z;
        int hundreds = 0;
        if (tidy(text, z, 16, 1) != 0)
            return refuse(why, cap, T(gui_scenario_why_cruise));
        if (z[0] == '\0') {
            d->cruise_ft = 0;
            return 0;
        }
        if (p[0] == 'F' && p[1] == 'L') {
            p += 2;
            hundreds = 1;
        } else if (p[0] == 'A' || p[0] == 'F') {
            p++;
            hundreds = 1;
        }
        while (*p == ' ')
            p++;
        if (slice_to_int(slice_cstr(p), 0, 60000, &v) != 0 || ((hundreds || strlen(p) <= 3) && v > 600))
            return refuse(why, cap, T(gui_scenario_why_cruise));
        d->cruise_ft = hundreds || strlen(p) <= 3 ? 100 * v : v;
        return 0;
    }
    case AED_C_ROUTE: return text_cell(text, d->route, sizeof d->route, 1, why, cap);
    case AED_C_REMARKS: return text_cell(text, d->remarks, sizeof d->remarks, 0, why, cap);
    case AED_C_SQUAWK:
        if (tidy(text, z, sizeof z, 0) != 0 || strlen(z) != 4 || strspn(z, "01234567") != 4 ||
            slice_to_int(slice_cstr(z), 0, 7777, &v) != 0)
            return refuse(why, cap, T(gui_scenario_why_squawk));
        d->squawk = v;
        return 0;
    case AED_C_AFTER:
        if (aed_parse_time(text, &v) != 0)
            return refuse(why, cap, T(gui_scenario_why_after));
        d->delay_s = v;
        return 0;
    case AED_C_DO: return set_commands(d, text, why, cap);
    case AED_C_XPDR:
        if (tidy(text, z, sizeof z, 1) != 0 || mode_typed(z) == '\0')
            return refuse(why, cap, T(gui_scenario_why_transponder));
        d->mode = mode_typed(z);
        return 0;
    case AED_C_ENGINE:
        if (tidy(text, z, sizeof z, 1) != 0 || engine_typed(z) == '\0')
            return refuse(why, cap, T(gui_scenario_why_engine));
        d->engine = engine_typed(z);
        d->unsaid &= ~SBX_AC_UNSAID_ENGINE;
        return 0;
    case AED_C_NOTE: return text_cell(text, d->note, sizeof d->note, 0, why, cap);
    default: return -1;
    }
}

int aed_test(const aed *e, size_t row, aed_col c, const char *text, char *why, size_t cap)
{
    const sbx_air_entry *x = aed_row(e, row);
    sbx_acdef d;
    int rc;
    if (x == NULL)
        return refuse(why, cap, T(gui_scenario_why_gone));
    if (!x->is_ac)
        return 0;
    if (sbx_acdef_copy(&d, &x->ac) != 0)
        return refuse(why, cap, T(gui_scenario_why_no_memory));
    rc = cell(e, e->view[row], c, text, &d, why, cap);
    sbx_acdef_free(&d);
    return rc;
}

/* An entry gets a new definition (moved in). */
static void put_def(aed *e, size_t entry, sbx_acdef *d)
{
    sbx_acdef_free(&e->d.e[entry].ac);
    e->d.e[entry].ac = *d;
    memset(d, 0, sizeof *d);
}

/* The name of a change of a column, for undo. */
static const char *change_label(aed_col c, size_t n, char *z, size_t cap)
{
    const int k = (int)n;
    z[0] = '\0';
#define CHANGED(name)                                                                  \
    if (n > 1)                                                                         \
        (void)text_snprintf(z, cap, TN(gui_scenario_undo_rows_##name, k), k);          \
    else                                                                               \
        put(z, cap, T(gui_scenario_undo_##name), NULL, NULL);                          \
    break
    switch (c) {
    case AED_C_CALLSIGN: CHANGED(callsign);
    case AED_C_TYPE: CHANGED(type);
    case AED_C_PLACE: CHANGED(place);
    case AED_C_RULES: CHANGED(rules);
    case AED_C_DEP: CHANGED(from);
    case AED_C_ARR: CHANGED(to);
    case AED_C_CRUISE: CHANGED(cruise);
    case AED_C_ROUTE: CHANGED(route);
    case AED_C_SQUAWK: CHANGED(squawk);
    case AED_C_AFTER: CHANGED(after);
    case AED_C_DO: CHANGED(commands);
    case AED_C_REMARKS: CHANGED(remarks);
    case AED_C_XPDR: CHANGED(transponder);
    case AED_C_ENGINE: CHANGED(engine);
    case AED_C_NOTE: CHANGED(note);
    default: break;
    }
#undef CHANGED
    return z;
}

static int set_text(aed *e, size_t entry, const char *text)
{
    char *z = dup(text);
    if (z == NULL)
        return -1;
    free(e->d.e[entry].text);
    e->d.e[entry].text = z;
    return 0;
}

int aed_set(aed *e, size_t row, aed_col c, const char *text, char *why, size_t cap)
{
    const sbx_air_entry *x = aed_row(e, row);
    char label[AED_LABEL];
    sbx_acdef d;
    if (x == NULL)
        return refuse(why, cap, T(gui_scenario_why_gone));
    if (!x->is_ac) {
        char z[AED_CELL];
        if (tidy(text, z, sizeof z, 0) != 0)
            return refuse(why, cap, T(gui_scenario_why_too_long));
        if (begin(e, T(gui_scenario_undo_change_heading), 0) != 0)
            return refuse(why, cap, T(gui_scenario_why_no_memory));
        if (set_text(e, e->view[row], z) != 0) {
            give_up(e);
            return refuse(why, cap, T(gui_scenario_why_no_memory));
        }
        done(e);
        return 0;
    }
    if (sbx_acdef_copy(&d, &x->ac) != 0)
        return refuse(why, cap, T(gui_scenario_why_no_memory));
    if (cell(e, e->view[row], c, text, &d, why, cap) != 0 ||
        begin(e, change_label(c, 1, label, sizeof label), 0) != 0) {
        sbx_acdef_free(&d);
        return -1;
    }
    if (c == AED_C_RULES && e->id[e->view[row]] == e->fresh)
        e->fresh = 0;
    put_def(e, e->view[row], &d);
    done(e);
    return 0;
}

/* The entries a command is for: those chosen, in the order of the view, or
 * the current one. malloc'd; aircraft only unless all. */
static size_t *targets(const aed *e, int all, size_t *n)
{
    size_t *v = malloc((e->nview + 1u) * sizeof *v), i;
    *n = 0;
    if (v == NULL)
        return NULL;
    if (e->nmark == 0) {
        if (e->cur < e->nview && (all || e->d.e[e->view[e->cur]].is_ac))
            v[(*n)++] = e->view[e->cur];
        return v;
    }
    for (i = 0; i < e->nview; i++)
        if (e->mark[e->view[i]] && (all || e->d.e[e->view[i]].is_ac))
            v[(*n)++] = e->view[i];
    return v;
}

int aed_set_marked(aed *e, aed_col c, const char *text, char *why, size_t cap)
{
    char label[AED_LABEL];
    size_t n, i;
    size_t *v = targets(e, 0, &n);
    sbx_acdef d;
    if (v == NULL || n == 0) {
        free(v);
        return refuse(why, cap, T(gui_scenario_why_choose_aircraft));
    }
    if (c == AED_C_CALLSIGN && n > 1) {
        free(v);
        return refuse(why, cap, T(gui_scenario_why_callsign_for_many));
    }
    if (begin(e, change_label(c, n, label, sizeof label), 0) != 0) {
        free(v);
        return refuse(why, cap, T(gui_scenario_why_no_memory));
    }
    for (i = 0; i < n; i++) {
        if (sbx_acdef_copy(&d, &e->d.e[v[i]].ac) != 0)
            break;
        if (cell(e, v[i], c, text, &d, why, cap) != 0) {
            sbx_acdef_free(&d);
            break;
        }
        put_def(e, v[i], &d);
    }
    free(v);
    if (i < n) {
        give_up(e);
        return -1;
    }
    done(e);
    return (int)n;
}

int aed_clear(aed *e, aed_col c)
{
    switch (c) {
    case AED_C_CALLSIGN:
    case AED_C_TYPE:
    case AED_C_PLACE:
    case AED_C_RULES:
    case AED_C_ENGINE: return -1; /* they have to be something */
    case AED_C_SQUAWK: return aed_set_marked(e, c, "0000", NULL, 0);
    case AED_C_XPDR: return aed_set_marked(e, c, "S", NULL, 0);
    default: return aed_set_marked(e, c, "", NULL, 0);
    }
}

/* Callsigns in use, for many new ones at once: a table instead of a walk through all rows for each. */
typedef struct {
    char (*v)[SBX_CALLSIGN_MAX + 1];
    size_t cap; /* a power of two, more than twice of what comes in */
    /* the last one that was looked for: all numbers after `from` up to `to` are in use */
    char stem[SBX_CALLSIGN_MAX + 1], tail[SBX_CALLSIGN_MAX + 1];
    size_t digits;
    uint64_t from, to;
} names;

static char *names_slot(const names *s, const char *z)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; z[i]; i++)
        h = (h ^ (unsigned char)up(z[i])) * 16777619u;
    for (i = (h ^ h >> 15) & (s->cap - 1u); s->v[i][0] && !same(s->v[i], z); i = (i + 1u) & (s->cap - 1u)) {}
    return s->v[i];
}

/* 1: it is there already. */
static int names_add(names *s, const char *z)
{
    char *q;
    if (z[0] == '\0')
        return 0;
    q = names_slot(s, z);
    if (q[0])
        return 1;
    put(q, SBX_CALLSIGN_MAX + 1u, z, NULL, NULL);
    return 0;
}

/* Those of the document, with room for so many more. */
static int names_init(names *s, const aed *e, size_t more)
{
    size_t i;
    memset(s, 0, sizeof *s);
    for (s->cap = 64; s->cap < 2u * (e->d.n + more) + 2u;)
        s->cap *= 2u;
    s->v = calloc(s->cap, sizeof *s->v);
    for (i = 0; s->v != NULL && i < e->d.n; i++)
        if (e->d.e[i].is_ac)
            (void)names_add(s, e->d.e[i].ac.callsign);
    return s->v != NULL ? 0 : -1;
}

static int in_use(const aed *e, const names *s, const char *z)
{
    return s != NULL ? names_slot(s, z)[0] != '\0' : callsign_at(e, z, NONE) >= 0;
}

static void next_callsign(const aed *e, names *set, const char *like, char out[SBX_CALLSIGN_MAX + 1])
{
    char z[SBX_CALLSIGN_MAX + 1], tail[SBX_CALLSIGN_MAX + 1];
    size_t n, d, t;
    uint64_t v = 0, i;
    int cut = 0;
    if (tidy(like, z, sizeof z, 1) != 0 || z[0] == '\0')
        put(z, sizeof z, e->apt != NULL && e->apt->registration[0] ? e->apt->registration : "N", "100", NULL);
    out[0] = '\0'; /* now: out may be like */
    if (callsign_ok(z) && !in_use(e, set, z)) {
        put(out, SBX_CALLSIGN_MAX + 1u, z, NULL, NULL);
        if (set != NULL)
            (void)names_add(set, z);
        return;
    }
    n = strlen(z);
    t = n;
    while (t > 0 && !is_digit(z[t - 1u])) /* "N123AB": the number is in the middle */
        t--;
    d = t;
    while (d > 0 && is_digit(z[d - 1u]) && t - d < 6u)
        d--;
    if (d == t) { /* no number: one behind it */
        t = d = n;
    }
    put(tail, sizeof tail, z + t, NULL, NULL);
    if (t > d)
        (void)slice_to_u64(slice_make(z + d, t - d), 10, &v);
    z[d] = '\0';
    if (set != NULL) { /* those between are in use since the last time */
        if (same(set->stem, z) && same(set->tail, tail) && set->digits == t - d && v >= set->from && v < set->to) {
            v = set->to;
        } else {
            put(set->stem, sizeof set->stem, z, NULL, NULL);
            put(set->tail, sizeof set->tail, tail, NULL, NULL);
            set->digits = t - d;
            set->from = v;
        }
        set->to = v;
    }
    for (i = 1; i < 100000u; i++) {
        char w[SBX_CALLSIGN_MAX + 8];
        gm_str s;
        gm_str_init(&s, w, sizeof w);
        gm_str_puts(&s, z);
        gm_str_zpad(&s, v + i, (int)(t - d));
        gm_str_puts(&s, tail);
        if (s.n > SBX_CALLSIGN_MAX) { /* no room for the number */
            if (tail[0])
                tail[0] = '\0';
            else if (d > 0)
                z[--d] = '\0';
            v = 0;
            cut = 1;
            continue;
        }
        if (callsign_ok(w) && !in_use(e, set, w)) {
            put(out, SBX_CALLSIGN_MAX + 1u, w, NULL, NULL);
            if (set != NULL) {
                set->to = cut ? set->from : v + i;
                (void)names_add(set, w);
            }
            return;
        }
    }
}

int aed_fill_down(aed *e, aed_col c, char *why, size_t cap)
{
    char label[AED_LABEL], text[AED_CELL], last[AED_CELL];
    size_t n, i;
    size_t *v = targets(e, 0, &n);
    int gap = 0;
    names used;
    memset(&used, 0, sizeof used);
    if (v == NULL || n < 2) {
        free(v);
        return refuse(why, cap, T(gui_scenario_why_choose_fill));
    }
    if (begin(e, change_label(c, n, label, sizeof label), 0) != 0) {
        free(v);
        return refuse(why, cap, T(gui_scenario_why_no_memory));
    }
    aed_get(e, aed_row_of(e, v[0]), c, text, sizeof text);
    put(last, sizeof last, text, NULL, NULL);
    if (c == AED_C_AFTER && n > 2)
        gap = e->d.e[v[1]].ac.delay_s - e->d.e[v[0]].ac.delay_s;
    /* what is to be filled does not stand in the way */
    if (c == AED_C_PLACE && e->d.e[v[0]].ac.at == SBX_AT_PARKING)
        for (i = 1; i < n; i++)
            if (e->d.e[v[i]].ac.at == SBX_AT_PARKING)
                e->d.e[v[i]].ac.at_name[0] = '\0';
    if (c == AED_C_CALLSIGN) {
        for (i = 1; i < n; i++)
            e->d.e[v[i]].ac.callsign[0] = '\0';
        if (names_init(&used, e, n) != 0) {
            free(v);
            give_up(e);
            return refuse(why, cap, T(gui_scenario_why_no_memory));
        }
    }
    for (i = 1; i < n; i++) {
        sbx_acdef d;
        if (c == AED_C_CALLSIGN) {
            char next[SBX_CALLSIGN_MAX + 1];
            next_callsign(e, &used, last, next);
            put(text, sizeof text, next, NULL, NULL);
            put(last, sizeof last, next, NULL, NULL);
        } else if (c == AED_C_PLACE && e->d.e[v[0]].ac.at == SBX_AT_PARKING) {
            char next[SBX_NAME_MAX + 1];
            aed_next_stand(e, last, e->d.e[v[i]].ac.type, next);
            if (next[0] == '\0') {
                refuse(why, cap, T(gui_scenario_why_few_stands));
                break;
            }
            put(text, sizeof text, next, NULL, NULL);
            put(last, sizeof last, next, NULL, NULL);
        } else if (gap != 0) {
            int t = e->d.e[v[0]].ac.delay_s + gap * (int)i;
            aed_put_time(t < 0 ? 0 : t > 86399 ? 86399 : t, text, sizeof text);
        }
        if (sbx_acdef_copy(&d, &e->d.e[v[i]].ac) != 0)
            break;
        if (c == AED_C_DO) { /* the list itself: it can be longer than the text of a cell */
            const sbx_acdef *from = &e->d.e[v[0]].ac;
            size_t j;
            while (d.ncmd > 0)
                sbx_acdef_remove_cmd(&d, d.ncmd - 1u);
            for (j = 0; j < from->ncmd && sbx_acdef_add_cmd(&d, from->cmd[j]) == 0; j++) {}
            if (j < from->ncmd) {
                refuse(why, cap, T(gui_scenario_why_no_memory));
                sbx_acdef_free(&d);
                break;
            }
        } else if (cell(e, v[i], c, text, &d, why, cap) != 0) {
            sbx_acdef_free(&d);
            break;
        }
        put_def(e, v[i], &d);
    }
    free(v);
    free(used.v);
    if (i < n) {
        give_up(e);
        return -1;
    }
    done(e);
    return (int)n - 1;
}

/* ---- when they join -------------------------------------------------------------------------------------- */

static int clip_time(long v) { return v < 0 ? 0 : v > 86399 ? 86399 : (int)v; }

int aed_shift_time(aed *e, size_t row, int seconds)
{
    size_t n, i;
    size_t *v = targets(e, 0, &n);
    int going = e->open && e->open_key == K_TIME;
    long by;
    if (v == NULL || n == 0 || aed_aircraft(e, row) == NULL || begin(e, T(gui_scenario_undo_times), K_TIME) != 0) {
        free(v);
        return -1;
    }
    if (!going || e->before.n != e->d.n)
        going = 0;
    /* from where they were when it began: one that reached the start comes back to its place */
    by = (long)seconds - (going ? e->before.e[e->view[row]].ac.delay_s : e->d.e[e->view[row]].ac.delay_s);
    for (i = 0; i < n; i++)
        e->d.e[v[i]].ac.delay_s = clip_time((going ? e->before.e[v[i]].ac.delay_s : e->d.e[v[i]].ac.delay_s) + by);
    free(v);
    done(e);
    return 0;
}

int aed_spread(aed *e, int first_s, int every_s)
{
    size_t n, i;
    size_t *v = targets(e, 0, &n);
    if (v == NULL || n == 0 || begin(e, T(gui_scenario_undo_times), K_SPREAD) != 0) {
        free(v);
        return -1;
    }
    for (i = 0; i < n; i++)
        e->d.e[v[i]].ac.delay_s = clip_time(first_s + (long)every_s * (long)i);
    free(v);
    done(e);
    return (int)n;
}

/* ---- names -------------------------------------------------------------------------------------------- */

void aed_next_callsign(const aed *e, const char *like, char out[SBX_CALLSIGN_MAX + 1]) { next_callsign(e, NULL, like, out); }

static int stand_taken(const aed *e, const char *stand)
{
    size_t i;
    for (i = 0; i < e->d.n; i++)
        if (e->d.e[i].is_ac && e->d.e[i].ac.at == SBX_AT_PARKING && same(e->d.e[i].ac.at_name, stand))
            return 1;
    return 0;
}

int aed_stand_use(const sbx_surface *s)
{
    char z[4];
    int i;
    if (s->use != 0)
        return s->use;
    for (i = 0; i < 3 && s->name[i]; i++)
        z[i] = (char)(s->name[i] >= 'a' && s->name[i] <= 'z' ? s->name[i] - 32 : s->name[i]);
    z[i] = '\0';
    if (z[0] == 'G' && z[1] == 'A' && !(z[2] >= 'A' && z[2] <= 'Z'))
        return SBX_USE_GA;
    return strcmp(z, "CAR") == 0 ? SBX_USE_CARGO : strcmp(z, "HEL") == 0 ? SBX_USE_HELICOPTER : strcmp(z, "MIL") == 0 ? SBX_USE_MILITARY : 0;
}

/* May it stand there? */
static int stand_fits(const sbx_surface *s, const sbx_type *t)
{
    int use = aed_stand_use(s);
    if (t == NULL)
        return 1;
    return (s->size == 0 || s->size >= sbx_type_size(t)) && (use == SBX_USE_HELICOPTER) == (t->engine == 'H') &&
           !(use == SBX_USE_AIRLINE && t->weight == 'S') && !(use == SBX_USE_GA && t->weight != 'S' && t->weight != 'M');
}

/* The next by its name, as people count: 201 goes on to 202, in whatever order the airport has them. */
void aed_next_stand(const aed *e, const char *after, const char *type, char out[SBX_NAME_MAX + 1])
{
    size_t i;
    int pass;
    const sbx_type *t = type != NULL ? sbx_type_find(type) : NULL;
    out[0] = '\0';
    if (e->apt == NULL)
        return;
    if (after == NULL)
        after = "";
    /* one that fits, then any */
    for (pass = 0; pass < 2 && out[0] == '\0'; pass++) {
        const sbx_surface *next = NULL, *first = NULL; /* after it; and the first of all, to begin again */
        for (i = 0; i < e->apt->ns; i++) {
            const sbx_surface *s = &e->apt->s[i];
            if (s->kind != SBX_PARKING || s->name[0] == '\0' || (pass == 0 && !stand_fits(s, t)))
                continue;
            if ((first != NULL && aed_natural(s->name, first->name) >= 0) &&
                (aed_natural(s->name, after) <= 0 || (next != NULL && aed_natural(s->name, next->name) >= 0)))
                continue; /* no better than what there is */
            if (stand_taken(e, s->name))
                continue;
            if (first == NULL || aed_natural(s->name, first->name) < 0)
                first = s;
            if (aed_natural(s->name, after) > 0 && (next == NULL || aed_natural(s->name, next->name) < 0))
                next = s;
        }
        if (next != NULL || first != NULL)
            put(out, SBX_NAME_MAX + 1u, (next != NULL ? next : first)->name, NULL, NULL);
    }
}

/* ---- rows ------------------------------------------------------------------------------------------------ */

/* Behind which entry new ones go: the last one chosen, or the current one. */
static size_t below(const aed *e)
{
    size_t i;
    if (e->nmark > 0)
        for (i = e->d.n; i > 0; i--)
            if (e->mark[i - 1u])
                return i;
    return e->cur < e->nview ? e->view[e->cur] + 1u : e->d.n;
}

/* Entries (copied) go in at `at` and are chosen; the first is current. */
static int add_entries(aed *e, size_t at, const sbx_air_entry *v, size_t n)
{
    unsigned *id = malloc((n + 1u) * sizeof *id), *order = view_ids(e);
    size_t i, shown = e->nview;
    int rc = -1;
    if (id == NULL || order == NULL || e->d.n + n > SBX_AIR_MAX_ENTRIES)
        goto out;
    for (i = 0; i < n; i++)
        id[i] = e->next_id++;
    if (splice(e, at, 0, v, id, n) != 0)
        goto out;
    view_again(e, order, shown);
    marks_none(e);
    if (n > 1)
        for (i = 0; i < n; i++)
            mark_one(e, at + i, 1);
    clamp(e, id[0], e->cur);
    e->anchor = id[0];
    rc = 0;
out:
    free(id);
    free(order);
    return rc;
}

int aed_insert(aed *e, const sbx_acdef *d, const char *label)
{
    sbx_air_entry x;
    memset(&x, 0, sizeof x);
    x.is_ac = 1;
    x.ac = *d; /* borrowed: add_entries copies */
    if (begin(e, label, 0) != 0)
        return -1;
    if (add_entries(e, below(e), &x, 1) != 0) {
        give_up(e);
        return -1;
    }
    done(e);
    return 0;
}

/* One like the aircraft at the cursor, or the last one before it: the next callsign, the next free stand. */
static void like(const aed *e, sbx_acdef *d, int at_end)
{
    const sbx_acdef *was = at_end ? NULL : aed_current(e);
    char why[AED_WHY], name[SBX_NAME_MAX + 1];
    size_t i;
    if (was == NULL)
        for (i = at_end ? e->d.n : below(e); i > 0 && was == NULL; i--)
            if (e->d.e[i - 1u].is_ac)
                was = &e->d.e[i - 1u].ac;
    sbx_acdef_init(d);
    if (was != NULL) {
        memcpy(d->type, was->type, sizeof d->type);
        d->engine = was->engine;
        d->rules = was->rules;
    }
    aed_next_callsign(e, was != NULL ? was->callsign : "", d->callsign);
    put(d->dep, 5, e->head.airport, NULL, NULL);
    d->squawk = aed_vfr_code(e);
    aed_next_stand(e, was != NULL && was->at == SBX_AT_PARKING ? was->at_name : "", d->type, name);
    if (name[0] && e->apt != NULL)
        (void)sbx_place_parking(d, e->apt, name, text_lang_now, why, sizeof why);
    else if (e->apt != NULL && sbx_apt_centre(e->apt, &d->pos) == 0)
        d->alt_ft = e->apt->field_ft;
}

int aed_new(aed *e, char *why, size_t cap)
{
    sbx_acdef d;
    int rc;
    if (no_room(e, 1, why, cap) != 0)
        return -1;
    refuse(why, cap, T(gui_scenario_why_no_memory));
    like(e, &d, 0);
    rc = aed_insert(e, &d, T(gui_scenario_undo_add));
    if (rc == 0)
        e->fresh = cur_id(e);
    sbx_acdef_free(&d);
    return rc;
}

int aed_add(aed *e, aed_col c, const char *text, int commit, char *why, size_t cap)
{
    sbx_acdef d;
    int rc = 0;
    if (no_room(e, 1, why, cap) != 0)
        return -1;
    like(e, &d, 1);
    if (text != NULL && text[0])
        rc = cell(e, e->d.n, c, text, &d, why, cap);
    if (rc == 0 && commit) {
        if (e->sort >= 0)
            aed_sort(e, -1, 0); /* it comes at the end, and is seen there */
        marks_none(e);
        e->cur = e->nview;
        rc = aed_insert(e, &d, T(gui_scenario_undo_add));
        if (rc != 0)
            (void)refuse(why, cap, T(gui_scenario_why_no_memory));
        else if (c != AED_C_RULES)
            e->fresh = cur_id(e);
    }
    sbx_acdef_free(&d);
    return rc;
}

/* A definition put where a spot is. */
static int put_spot(const aed *e, sbx_acdef *d, const aed_spot *s, char *why, size_t cap)
{
    if (e->apt != NULL && s->at == SBX_AT_PARKING)
        return sbx_place_parking(d, e->apt, s->name, text_lang_now, why, cap);
    if (e->apt != NULL && s->at == SBX_AT_FINAL)
        return sbx_place_final(d, e->apt, s->name, s->nm, text_lang_now, why, cap);
    if (e->apt != NULL && s->at == SBX_AT_RADIAL)
        return sbx_place_radial(d, e->apt, s->bearing, s->nm, d->alt_ft, text_lang_now, why, cap);
    if (d->at != SBX_AT_POSITION)
        d->unsaid &= ~(SBX_AC_UNSAID_ALT | SBX_AC_UNSAID_SPEED);
    d->at = SBX_AT_POSITION;
    d->at_name[0] = '\0';
    d->pos = s->pos;
    d->resolved = 1;
    return 0;
}

int aed_new_at(aed *e, const aed_spot *s, char *why, size_t cap)
{
    sbx_acdef d;
    int rc;
    if (no_room(e, 1, why, cap) != 0)
        return -1;
    like(e, &d, 0);
    if (s->at != SBX_AT_PARKING) { /* it comes from somewhere */
        put(d.arr, sizeof d.arr, d.dep, NULL, NULL);
        d.dep[0] = '\0';
    }
    rc = put_spot(e, &d, s, why, cap);
    if (rc == 0 && aed_insert(e, &d, T(gui_scenario_undo_add)) != 0)
        rc = refuse(why, cap, T(gui_scenario_why_no_memory));
    sbx_acdef_free(&d);
    return rc;
}

int aed_new_heading(aed *e, const char *text, char *why, size_t cap)
{
    sbx_air_entry x;
    char z[AED_CELL];
    if (no_room(e, 1, why, cap) != 0)
        return -1;
    refuse(why, cap, T(gui_scenario_why_no_memory));
    if (tidy(text, z, sizeof z, 0) != 0)
        return -1;
    memset(&x, 0, sizeof x);
    x.text = z;
    if (e->sort >= 0)
        aed_sort(e, -1, 0); /* headings have their place only in the file's order */
    if (begin(e, T(gui_scenario_undo_add_heading), 0) != 0)
        return -1;
    if (add_entries(e, below(e), &x, 1) != 0) {
        give_up(e);
        return -1;
    }
    done(e);
    return 0;
}

/* On final, or before a fix on the same route, behind the last one that is there at the same time, as far as that is behind the one
 * before it. */
static double behind(const aed *e, const sbx_acdef *d)
{
    const double most = d->at == SBX_AT_FIX ? 500.0 : 100.0;
    double last = d->at_nm, before = -1e9, step;
    size_t i;
    for (i = 0; i < e->d.n; i++) {
        const sbx_acdef *x = &e->d.e[i].ac;
        if (!e->d.e[i].is_ac || x->at != d->at || x->delay_s != d->delay_s || !same(x->at_name, d->at_name) ||
            (d->at == SBX_AT_FIX && !same(x->route, d->route)))
            continue;
        if (x->at_nm > last) {
            before = last;
            last = x->at_nm;
        } else if (x->at_nm < last && x->at_nm > before)
            before = x->at_nm;
    }
    step = before > -1e8 ? last - before : 5.0;
    step = step < 2.0 || step > 20.0 ? 5.0 : step;
    return last + step <= most ? last + step : d->at_nm;
}

int aed_duplicate(aed *e, char *why, size_t cap)
{
    size_t n, i, last = 0;
    size_t *v = targets(e, 1, &n);
    sbx_air_entry *w;
    char label[AED_LABEL];
    int rc = -1;
    names used;
    memset(&used, 0, sizeof used);
    if (v == NULL || n == 0 || no_room(e, n, why, cap) != 0) {
        free(v);
        return n == 0 ? refuse(why, cap, T(gui_scenario_why_choose_one)) : -1;
    }
    refuse(why, cap, T(gui_scenario_why_no_memory));
    w = calloc(n, sizeof *w);
    if (w == NULL || names_init(&used, e, n) != 0) {
        free(v);
        free(w);
        return -1;
    }
    (void)text_snprintf(label, sizeof label, TN(gui_scenario_undo_duplicate, n), (int)n);
    if (begin(e, label, 0) != 0)
        goto out;
    for (i = 0; i < n; i++) {
        if (ent_copy(&w[i], &e->d.e[v[i]]) != 0) {
            give_up(e);
            goto out;
        }
        last = v[i] >= last ? v[i] + 1u : last;
    }
    /* one by one, so that each name and stand is taken for the next */
    marks_none(e);
    for (i = 0; i < n; i++) {
        if (w[i].is_ac) {
            char stand[SBX_NAME_MAX + 1];
            next_callsign(e, &used, w[i].ac.callsign, w[i].ac.callsign);
            if (w[i].ac.at == SBX_AT_PARKING) {
                aed_next_stand(e, w[i].ac.at_name, w[i].ac.type, stand);
                if (stand[0])
                    put(w[i].ac.at_name, sizeof w[i].ac.at_name, stand, NULL, NULL);
            } else if (w[i].ac.at == SBX_AT_FINAL || w[i].ac.at == SBX_AT_FIX)
                w[i].ac.at_nm = behind(e, &w[i].ac);
        }
        if (add_entries(e, last + i, &w[i], 1) != 0) {
            give_up(e);
            goto out;
        }
    }
    marks_none(e);
    for (i = 0; n > 1 && i < n; i++)
        mark_one(e, last + i, 1);
    done(e);
    rc = 0;
out:
    free(used.v);
    ents_free(w, n);
    free(v);
    return rc;
}

int aed_delete(aed *e)
{
    size_t n, i, row = e->nview;
    size_t *v = targets(e, 1, &n);
    unsigned char *gone;
    unsigned *order, after = 0;
    size_t shown = e->nview;
    char label[AED_LABEL];
    if (v == NULL || n == 0) {
        free(v);
        return -1;
    }
    if (n > 1)
        (void)text_snprintf(label, sizeof label, TN(gui_scenario_undo_delete_rows, n), (int)n);
    else if (e->d.e[v[0]].is_ac)
        (void)text_snprintf(label, sizeof label, T(gui_scenario_undo_delete), e->d.e[v[0]].ac.callsign);
    else
        put(label, sizeof label, T(gui_scenario_undo_delete_heading), NULL, NULL);
    gone = calloc(e->d.n + 1u, 1);
    order = view_ids(e);
    if (gone == NULL || order == NULL || begin(e, label, 0) != 0) {
        free(gone);
        free(order);
        free(v);
        return -1;
    }
    for (i = 0; i < n; i++) {
        size_t r = aed_row_of(e, v[i]);
        gone[v[i]] = 1;
        row = r < row ? r : row;
    }
    /* the cursor goes to the row that comes to where the first one was */
    for (i = row; i < e->nview && after == 0; i++)
        if (!gone[e->view[i]])
            after = e->id[e->view[i]];
    marks_none(e);
    for (i = e->d.n; i > 0; i--)
        if (gone[i - 1u])
            (void)splice(e, i - 1u, 1, NULL, NULL, 0);
    view_again(e, order, shown);
    clamp(e, after, row);
    e->anchor = cur_id(e);
    free(gone);
    free(order);
    free(v);
    done(e);
    return 0;
}

/* An entry moves in the file, with its id and mark. */
static int move_entry(aed *e, size_t from, size_t to)
{
    unsigned id = e->id[from];
    unsigned char m = e->mark[from];
    if (sbx_air_move(&e->d, from, to) != 0)
        return -1;
    if (from < to) {
        memmove(e->id + from, e->id + from + 1u, (to - from) * sizeof *e->id);
        memmove(e->mark + from, e->mark + from + 1u, to - from);
    } else {
        memmove(e->id + to + 1u, e->id + to, (from - to) * sizeof *e->id);
        memmove(e->mark + to + 1u, e->mark + to, from - to);
    }
    e->id[to] = id;
    e->mark[to] = m;
    return 0;
}

int aed_move(aed *e, int down)
{
    size_t n, i;
    size_t *v;
    unsigned id = cur_id(e);
    if (e->sort >= 0) /* a sorted view shows no order to move in */
        return -1;
    v = targets(e, 1, &n);
    if (v == NULL || n == 0 || (down ? v[n - 1u] + 1u >= e->d.n : v[0] == 0) ||
        begin(e, n == 1 ? T(gui_scenario_undo_move_row) : T(gui_scenario_undo_move_rows), 0) != 0) {
        free(v);
        return -1;
    }
    for (i = 0; i < n; i++) {
        size_t from = down ? v[n - 1u - i] : v[i];
        if (move_entry(e, from, down ? from + 1u : from - 1u) != 0) {
            give_up(e);
            free(v);
            return -1;
        }
    }
    free(v);
    view_again(e, NULL, 0);
    clamp(e, id, e->cur);
    done(e);
    return 0;
}

int aed_move_to(aed *e, size_t row, size_t before)
{
    size_t to;
    if (e->sort >= 0 || row >= e->nview || before > e->nview || before == row || before == row + 1u)
        return -1;
    to = before > row ? before - 1u : before;
    if (begin(e, T(gui_scenario_undo_move_row), 0) != 0)
        return -1;
    if (move_entry(e, row, to) != 0) {
        give_up(e);
        return -1;
    }
    view_again(e, NULL, 0);
    e->cur = to;
    e->anchor = cur_id(e);
    done(e);
    return 0;
}

int aed_sort_apply(aed *e)
{
    unsigned *order;
    size_t i, k, n = e->nview, to = 0;
    unsigned id = cur_id(e);
    if (e->sort < 0 || (order = view_ids(e)) == NULL)
        return -1;
    if (begin(e, T(gui_scenario_undo_sort), 0) != 0) {
        free(order);
        return -1;
    }
    /* headings stay in front, where they said something about the whole */
    for (i = 0; i < e->d.n; i++)
        if (!e->d.e[i].is_ac) {
            if (i != to && move_entry(e, i, to) != 0)
                break;
            to++;
        }
    for (k = 0; k < n; k++) {
        for (i = to; i < e->d.n && e->id[i] != order[k]; i++)
            ;
        if (i < e->d.n && (i == to || move_entry(e, i, to) == 0))
            to++;
    }
    free(order);
    e->sort = -1;
    view_again(e, NULL, 0);
    clamp(e, id, 0);
    done(e);
    return 0;
}

int aed_copy(aed *e, buf *out)
{
    size_t n, i, start = out->len;
    size_t *v;
    if (e->nmark == 0) { /* a cell */
        char z[AED_CELL];
        if (e->cur >= e->nview)
            return -1;
        aed_get(e, e->cur, (aed_col)e->col, z, sizeof z);
        buf_puts(out, z);
        return out->err ? -1 : 0;
    }
    v = targets(e, 1, &n);
    if (v == NULL)
        return -1;
    aed_update(e);
    sbx_air_free(&e->clip);
    sbx_air_init(&e->clip);
    for (i = 0; i < n; i++) {
        const sbx_air_entry *x = &e->d.e[v[i]];
        sbx_air one;
        if ((x->is_ac ? sbx_air_insert(&e->clip, e->clip.n, &x->ac)
                      : sbx_air_insert_text(&e->clip, e->clip.n, or_empty(x->text))) != 0)
            break;
        /* row by row: one that has no place yet does not keep the others back */
        sbx_air_init(&one);
        one.e = &e->clip.e[e->clip.n - 1u];
        one.n = one.cap = 1;
        if (!x->is_ac || x->ac.resolved || x->ac.at == SBX_AT_POSITION)
            (void)sbx_air_write(&one, out, NULL);
    }
    free(v);
    free(e->clip_text);
    e->clip_text = NULL;
    if (out->err || i < n)
        return -1;
    if (out->len == start && sbx_scenario_write(&e->clip, out) != 0) /* none has a place without the airport: as openfsd writes them */
        return -1;
    e->clip_text = malloc(out->len - start + 1u);
    if (e->clip_text != NULL && out->len > start) {
        memcpy(e->clip_text, out->p + start, out->len - start);
        e->clip_text[out->len - start] = '\0';
    }
    return 0;
}

/* The same text, whatever the line ends became on their way. */
static int same_text(const char *a, slice b)
{
    size_t i = 0;
    for (;; a++) {
        while (*a == '\r')
            a++;
        while (i < b.n && b.p[i] == '\r')
            i++;
        if (*a == '\0' || i >= b.n)
            break;
        if (*a != b.p[i++])
            return 0;
    }
    while (*a == '\n' || *a == '\r')
        a++;
    while (i < b.n && (b.p[i] == '\n' || b.p[i] == '\r'))
        i++;
    return *a == '\0' && i >= b.n;
}

/* Rows from a spreadsheet, or aircraft lines? *tabs: the first. */
static int looks_like_rows(slice t, int *tabs)
{
    slice line;
    *tabs = 0;
    while (slice_next_line(&t, &line)) {
        size_t i, colon = 0, tab = 0;
        if (line.p[0] == ';')
            continue;
        if (line.p[0] == '{')
            return 1;
        for (i = 0; i < line.n; i++) {
            colon += line.p[i] == ':';
            tab += line.p[i] == '\t';
        }
        if (tab >= 13 && tab > colon) {
            *tabs = 1;
            return 1;
        }
        return colon >= 13;
    }
    return 0;
}

int aed_paste(aed *e, slice text, char *why, size_t cap)
{
    sbx_air got;
    int tabs = 0, own;
    size_t i, n, at;
    sbx_issues bad;
    names used, all;
    own = e->clip_text != NULL && e->clip.n > 0 && same_text(e->clip_text, text);
    if (!own && !looks_like_rows(text, &tabs)) { /* for cells */
        char *z;
        int rc;
        while (text.n > 0 && (text.p[text.n - 1u] == '\n' || text.p[text.n - 1u] == '\r'))
            text.n--;
        z = malloc(text.n + 1u);
        if (z == NULL || text.n >= AED_CELL) {
            free(z);
            return refuse(why, cap, T(gui_scenario_why_paste_too_long));
        }
        if (text.n > 0)
            memcpy(z, text.p, text.n);
        z[text.n] = '\0';
        if (e->nview == 0)
            rc = refuse(why, cap, T(gui_scenario_why_paste_empty));
        else if (e->nmark == 0)
            rc = aed_set(e, e->cur, (aed_col)e->col, z, why, cap) == 0 ? 1 : -1;
        else
            rc = aed_set_marked(e, (aed_col)e->col, z, why, cap);
        free(z);
        return rc;
    }
    if (own) {
        if (sbx_air_copy(&got, &e->clip) != 0)
            return refuse(why, cap, T(gui_scenario_why_no_memory));
    } else {
        int rc;
        buf b;
        buf_init(&b, SBX_COPY_MAX);
        buf_put(&b, text.p, text.n);
        for (i = 0; tabs && i < b.len; i++) /* columns become fields */
            if (b.p[i] == '\t')
                b.p[i] = ':';
        sbx_issues_init(&bad);
        rc = b.err ? -1 : sbx_scenario_read(buf_slice(&b), &got, &bad, NULL);
        buf_free(&b);
        if (rc != 0 || got.n == 0) {
            refuse(why, cap, bad.n > 0 ? bad.v[0].text : T(gui_scenario_why_paste));
            sbx_issues_free(&bad);
            if (rc == 0)
                sbx_air_free(&got);
            return -1;
        }
        sbx_issues_free(&bad);
    }
    if (no_room(e, got.n, why, cap) != 0) {
        sbx_air_free(&got);
        return -1;
    }
    /* callsigns that are there already, here or among the new ones, go on to a free one */
    if (names_init(&used, e, got.n) != 0 || names_init(&all, e, 2u * got.n) != 0) {
        free(used.v);
        sbx_air_free(&got);
        return refuse(why, cap, T(gui_scenario_why_no_memory));
    }
    for (i = 0; i < got.n; i++)
        if (got.e[i].is_ac)
            (void)names_add(&all, got.e[i].ac.callsign);
    for (i = 0; i < got.n; i++) {
        char *z = got.e[i].ac.callsign;
        if (got.e[i].is_ac && names_add(&used, z)) {
            next_callsign(e, &all, z, z);
            (void)names_add(&used, z);
        }
    }
    free(used.v);
    free(all.v);
    {
        char label[AED_LABEL];
        (void)text_snprintf(label, sizeof label, TN(gui_scenario_undo_paste, got.n), (int)got.n);
        at = below(e);
        if (begin(e, label, 0) != 0 || add_entries(e, at, got.e, got.n) != 0) {
            give_up(e);
            sbx_air_free(&got);
            return refuse(why, cap, T(gui_scenario_why_no_memory));
        }
    }
    n = got.n;
    sbx_air_free(&got);
    done(e);
    return (int)n;
}

int aed_set_command(aed *e, size_t row, size_t i, const char *line, char *why, size_t cap)
{
    const sbx_acdef *was = aed_aircraft(e, row);
    sbx_acdef d;
    char z[SBX_LINE_MAX + 1], *all[SBX_AIR_MAX_DO];
    size_t n = 0, k;
    int bad = 0;
    if (was == NULL || i > was->ncmd || sbx_acdef_copy(&d, was) != 0)
        return refuse(why, cap, T(gui_scenario_why_gone));
    if (tidy(line, z, sizeof z, 0) != 0) {
        sbx_acdef_free(&d);
        return refuse(why, cap, T(gui_scenario_why_too_long));
    }
    if (i == was->ncmd && z[0] && was->ncmd >= SBX_AIR_MAX_DO) {
        sbx_acdef_free(&d);
        return refuse_with(why, cap, T(gui_scenario_why_commands), (int)SBX_AIR_MAX_DO);
    }
    for (k = 0; k < was->ncmd; k++)
        all[n++] = was->cmd[k];
    while (d.ncmd > 0)
        sbx_acdef_remove_cmd(&d, d.ncmd - 1u);
    for (k = 0; k < n; k++)
        if (k != i)
            bad |= sbx_acdef_add_cmd(&d, all[k]) != 0;
        else if (z[0])
            bad |= sbx_acdef_add_cmd(&d, z) != 0;
    if (i == n && z[0])
        bad |= sbx_acdef_add_cmd(&d, z) != 0;
    if (bad || begin(e, T(gui_scenario_undo_commands), 0) != 0) {
        sbx_acdef_free(&d);
        return refuse(why, cap, T(gui_scenario_why_no_memory));
    }
    put_def(e, e->view[row], &d);
    done(e);
    return 0;
}

int aed_move_command(aed *e, size_t row, size_t i, int down)
{
    const sbx_acdef *d = aed_aircraft(e, row);
    size_t j = down ? i + 1u : i - 1u;
    char *t;
    sbx_acdef *w;
    if (d == NULL || i >= d->ncmd || (!down && i == 0) || j >= d->ncmd || begin(e, T(gui_scenario_undo_commands), 0) != 0)
        return -1;
    w = &e->d.e[e->view[row]].ac;
    t = w->cmd[i];
    w->cmd[i] = w->cmd[j];
    w->cmd[j] = t;
    done(e);
    return 0;
}

/* ---- places ------------------------------------------------------------------------------------------------- */

int aed_place_stand(aed *e, const char *stand, char *why, size_t cap)
{
    size_t n, i;
    size_t *v = targets(e, 0, &n);
    char name[SBX_NAME_MAX + 1];
    int s;
    if (e->apt == NULL || (s = sbx_apt_find(e->apt, SBX_PARKING, stand, NULL)) < 0) {
        free(v);
        return refuse_with(why, cap, T(gui_scenario_why_no_stand), stand);
    }
    if (v == NULL || n == 0 || begin(e, T(gui_scenario_undo_place), 0) != 0) {
        free(v);
        return refuse(why, cap, T(gui_scenario_why_choose_aircraft));
    }
    put(name, sizeof name, e->apt->s[s].name, NULL, NULL);
    for (i = 0; i < n; i++) /* they leave where they are first */
        if (n > 1 && e->d.e[v[i]].ac.at == SBX_AT_PARKING)
            e->d.e[v[i]].ac.at_name[0] = '\0';
    for (i = 0; i < n; i++) {
        sbx_acdef *d = &e->d.e[v[i]].ac;
        if (i > 0) {
            char next[SBX_NAME_MAX + 1];
            aed_next_stand(e, name, d->type, next);
            if (next[0] == '\0') {
                refuse(why, cap, T(gui_scenario_why_few_stands));
                break;
            }
            put(name, sizeof name, next, NULL, NULL);
        }
        if (sbx_place_parking(d, e->apt, name, text_lang_now, why, cap) != 0)
            break;
        d->have_alt = d->have_speed = 0;
    }
    free(v);
    if (i < n) {
        give_up(e);
        return -1;
    }
    done(e);
    return 0;
}

int aed_place_final(aed *e, const char *runway, double nm, double every, char *why, size_t cap)
{
    size_t n, i;
    size_t *v = targets(e, 0, &n);
    if (e->apt == NULL || v == NULL || n == 0 || !(nm >= 0.1 && every >= 0.0 && nm + every * (double)(n - 1u) <= 100.0) || begin(e, T(gui_scenario_undo_place), K_PLACE) != 0) {
        free(v);
        return refuse(why, cap, e->apt == NULL ? T(gui_scenario_why_needs_airport) : T(gui_scenario_why_distance));
    }
    for (i = 0; i < n; i++) {
        sbx_acdef *d = &e->d.e[v[i]].ac;
        int alt = d->at == SBX_AT_FINAL && d->have_alt, kt = d->at == SBX_AT_FINAL && d->have_speed;
        double a = d->alt_ft, s = d->speed_kt;
        if (sbx_place_final(d, e->apt, runway, nm + every * (double)i, text_lang_now, why, cap) != 0)
            break;
        d->have_alt = alt; /* what was said about altitude and speed stays */
        d->have_speed = kt;
        d->alt_ft = alt ? a : d->alt_ft;
        d->speed_kt = kt ? s : d->speed_kt;
    }
    free(v);
    if (i < n) {
        give_up(e);
        return -1;
    }
    done(e);
    return 0;
}

int aed_place_radial(aed *e, double bearing, double nm, double alt, char *why, size_t cap)
{
    size_t n, i;
    size_t *v = targets(e, 0, &n);
    if (e->apt == NULL || v == NULL || n == 0 || !(nm > 0.0 && nm <= 250.0) || !(bearing >= 0.0 && bearing <= 360.0) ||
        begin(e, T(gui_scenario_undo_place), K_PLACE) != 0) {
        free(v);
        return refuse(why, cap, e->apt == NULL ? T(gui_scenario_why_needs_airport) : T(gui_scenario_why_radial));
    }
    for (i = 0; i < n; i++) {
        sbx_acdef *d = &e->d.e[v[i]].ac;
        int kt = d->at == SBX_AT_RADIAL && d->have_speed;
        double s = d->speed_kt;
        if (sbx_place_radial(d, e->apt, bearing, nm, alt, text_lang_now, why, cap) != 0)
            break;
        d->have_alt = 1;
        d->have_speed = kt;
        d->speed_kt = kt ? s : d->speed_kt;
    }
    free(v);
    if (i < n) {
        give_up(e);
        return -1;
    }
    done(e);
    return 0;
}

int aed_place_way(aed *e, const char *place, double every, char *why, size_t cap)
{
    size_t n, i;
    size_t *v;
    sbx_acdef p;
    int bad;
    sbx_acdef_init(&p);
    bad = !way_place(place, &p);
    v = targets(e, 0, &n);
    if (bad || v == NULL || n == 0 || !(every >= 0.0 && p.at_nm + every * (double)(n - 1u) <= 500.0) || begin(e, T(gui_scenario_undo_place), K_PLACE) != 0) {
        free(v);
        return refuse(why, cap, bad ? T(gui_scenario_range_begins) : T(gui_scenario_why_far));
    }
    for (i = 0; i < n; i++) {
        sbx_acdef *d = &e->d.e[v[i]].ac;
        if (d->at != SBX_AT_FIX && d->at != SBX_AT_ROUTE)
            d->have_alt = d->have_speed = 0; /* as it is there by its plan */
        d->at = p.at;
        put(d->at_name, sizeof d->at_name, p.at_name, NULL, NULL);
        d->at_nm = p.at_nm + (p.at == SBX_AT_FIX ? every * (double)i : 0.0);
        d->at_bearing = 0.0;
        d->have_heading = 0;
        d->resolved = 0;
    }
    free(v);
    done(e);
    return 0;
}

static void free_place(const aed *e, sbx_acdef *d, sbx_pt at)
{
    if (d->at != SBX_AT_POSITION && !d->resolved) {
        d->alt_ft = e->apt != NULL ? e->apt->field_ft : 0.0;
        d->speed_kt = 0.0;
        d->heading = 360.0;
    }
    if (d->at != SBX_AT_POSITION)
        d->unsaid &= ~(SBX_AC_UNSAID_ALT | SBX_AC_UNSAID_SPEED);
    d->at = SBX_AT_POSITION;
    d->at_name[0] = '\0';
    d->at_nm = d->at_bearing = 0.0;
    d->have_alt = d->have_speed = 0;
    d->pos = at;
    d->resolved = 1;
}

int aed_place_free(aed *e, char *why, size_t cap)
{
    size_t n, i;
    size_t *v;
    aed_update(e);
    v = targets(e, 0, &n);
    for (i = 0; v != NULL && i < n; i++)
        if (!e->d.e[v[i]].ac.resolved) {
            const char *who = e->d.e[v[i]].ac.callsign;
            if (who[0] == '\0')
                refuse(why, cap, e->apt == NULL ? T(gui_scenario_why_where_needs_airport_unnamed) : T(gui_scenario_why_where_unknown_unnamed));
            else
                refuse_with(why, cap, e->apt == NULL ? T(gui_scenario_why_where_needs_airport) : T(gui_scenario_why_where_unknown), who);
            free(v);
            return -1;
        }
    if (v == NULL || n == 0 || begin(e, T(gui_scenario_undo_place), K_PLACE) != 0) {
        free(v);
        return refuse(why, cap, T(gui_scenario_why_choose_one));
    }
    for (i = 0; i < n; i++)
        free_place(e, &e->d.e[v[i]].ac, e->d.e[v[i]].ac.pos);
    free(v);
    done(e);
    return 0;
}

int aed_place_at(aed *e, sbx_pt at)
{
    size_t n, i;
    size_t *v;
    aed_update(e); /* the altitude and speed it has now stay */
    v = targets(e, 0, &n);
    if (v == NULL || n != 1 || begin(e, T(gui_scenario_undo_place), K_PLACE) != 0) {
        free(v);
        return -1;
    }
    for (i = 0; i < n; i++)
        free_place(e, &e->d.e[v[i]].ac, at);
    free(v);
    done(e);
    return 0;
}

static int set_number(aed *e, const char *label, unsigned key, int what, double x)
{
    size_t n, i;
    size_t *v;
    aed_update(e);
    v = targets(e, 0, &n);
    if (v == NULL || n == 0 || begin(e, label, key) != 0) {
        free(v);
        return -1;
    }
    for (i = 0; i < n; i++) {
        sbx_acdef *d = &e->d.e[v[i]].ac;
        int worked_out = x <= AED_AUTO;
        if (what == 2) {
            if (d->at == SBX_AT_POSITION)
                d->heading = x > 0.0 ? x : 360.0;
        } else if (d->at == SBX_AT_PARKING) {
            continue; /* it stands there */
        } else if (what == 0) {
            d->have_alt = d->at == SBX_AT_RADIAL || ((d->at == SBX_AT_FINAL || d->at == SBX_AT_FIX || d->at == SBX_AT_ROUTE) && !worked_out);
            if (!worked_out)
                d->alt_ft = x;
            else if (d->at != SBX_AT_FINAL)
                d->alt_ft = e->apt == NULL ? 0.0 : d->at == SBX_AT_RADIAL ? e->apt->pattern_ft : e->apt->field_ft;
            d->unsaid &= ~SBX_AC_UNSAID_ALT;
            if (worked_out) /* the field is empty now: on the ground */
                sbx_acdef_leave_open(d, SBX_AC_UNSAID_ALT);
        } else {
            d->have_speed = d->at != SBX_AT_POSITION && !worked_out;
            if (!worked_out || d->at == SBX_AT_POSITION)
                d->speed_kt = worked_out ? 0.0 : x;
            d->unsaid &= ~SBX_AC_UNSAID_SPEED;
            if (worked_out)
                sbx_acdef_leave_open(d, SBX_AC_UNSAID_SPEED);
        }
    }
    free(v);
    done(e);
    return 0;
}

int aed_set_alt(aed *e, double ft) { return ft <= 60000.0 ? set_number(e, T(gui_scenario_undo_altitude), K_ALT, 0, ft) : -1; }
int aed_set_speed(aed *e, double kt) { return kt <= 700.0 ? set_number(e, T(gui_scenario_undo_speed), K_SPEED, 1, kt) : -1; }
int aed_set_heading(aed *e, double h)
{
    return h >= 0.0 && h <= 360.0 ? set_number(e, T(gui_scenario_undo_turn), K_HEADING, 2, h) : -1;
}

long aed_on_stand(const aed *e, const char *stand, long except)
{
    size_t i;
    for (i = 0; i < e->nview; i++)
        if ((long)i != except && e->d.e[e->view[i]].is_ac && e->d.e[e->view[i]].ac.at == SBX_AT_PARKING &&
            same(e->d.e[e->view[i]].ac.at_name, stand))
            return (long)i;
    return -1;
}

int aed_unnamed(const aed *e)
{
    size_t i;
    int n = 0;
    for (i = 0; i < e->d.n; i++)
        n += e->d.e[i].is_ac && e->d.e[i].ac.at == SBX_AT_POSITION && e->d.e[i].ac.speed_kt <= 0.0;
    return n;
}

int aed_name_places(aed *e)
{
    int n;
    if (e->apt == NULL || begin(e, T(gui_scenario_undo_name_places), 0) != 0)
        return -1;
    n = sbx_scenario_name_places(&e->d, e->apt);
    if (n < 0) {
        give_up(e);
        return -1;
    }
    done(e);
    return n;
}

/* ---- on the map ------------------------------------------------------------------------------------------------ */

typedef struct {
    double x, y;
} xy;

static xy flat(sbx_pt o, sbx_pt p)
{
    xy v;
    v.x = (p.lon - o.lon) * 60.0 * FT_PER_NM * cos(o.lat * DEG);
    v.y = (p.lat - o.lat) * 60.0 * FT_PER_NM;
    return v;
}

static int placed(const sbx_acdef *d) { return d->at == SBX_AT_POSITION || d->resolved; }

long aed_hit(const aed *e, sbx_pt at, double tol)
{
    size_t i;
    long best = -1;
    double bd = tol;
    for (i = 0; i < e->nview; i++) {
        const sbx_air_entry *x = &e->d.e[e->view[i]];
        double d;
        if (!x->is_ac || !placed(&x->ac))
            continue;
        d = hypot(flat(at, x->ac.pos).x, flat(at, x->ac.pos).y);
        if (i == e->cur)
            d *= 0.5; /* of two on one spot, the current one */
        if (d <= bd) {
            bd = d;
            best = (long)i;
        }
    }
    return best;
}

int aed_handle(const aed *e, double tol, sbx_pt *at)
{
    const sbx_acdef *d = aed_current(e);
    if (d == NULL || d->at != SBX_AT_POSITION || e->nmark > 1)
        return 0;
    *at = sbx_offset(d->pos, sbx_norm360(d->heading - (e->apt != NULL ? e->apt->magvar : 0.0)), AED_HANDLE * tol / FT_PER_NM);
    return 1;
}

int aed_press(aed *e, sbx_pt at, double tol, int add)
{
    long r;
    sbx_pt h;
    e->grab_turn = 0;
    aed_update(e);
    if (!add && aed_handle(e, tol, &h) && hypot(flat(at, h).x, flat(at, h).y) <= tol) {
        e->grab = cur_id(e);
        e->grab_turn = 1;
        e->drag = AED_D_WAIT;
        return e->drag;
    }
    r = aed_hit(e, at, tol);
    if (r < 0) {
        e->drag = AED_D_PAN;
        return e->drag;
    }
    if (add) {
        aed_mark(e, (size_t)r, !aed_marked(e, (size_t)r));
        e->drag = AED_D_PAN;
        return e->drag;
    }
    if ((size_t)r != e->cur || e->nmark > 0)
        aed_go(e, (size_t)r, -1, 0);
    e->grab = cur_id(e);
    e->drag = AED_D_WAIT;
    return e->drag;
}

/* What a place is near to: a stand, the final of a runway, or nothing. */
static aed_spot spot_at(const aed *e, sbx_pt at, double tol, int freely, const sbx_acdef *was)
{
    aed_spot s;
    size_t i;
    int end;
    double best = tol;
    memset(&s, 0, sizeof s);
    s.at = SBX_AT_POSITION;
    s.pos = at;
    if (e->apt == NULL || freely)
        return s;
    for (i = 0; i < e->apt->ns; i++) {
        const sbx_surface *f = &e->apt->s[i];
        double d;
        if (f->kind != SBX_PARKING)
            continue;
        d = hypot(flat(at, f->pt[0]).x, flat(at, f->pt[0]).y);
        if (d <= best) {
            best = d;
            s.at = SBX_AT_PARKING;
            put(s.name, sizeof s.name, f->name, NULL, NULL);
            s.pos = f->pt[0];
        }
    }
    if (s.at == SBX_AT_PARKING)
        return s;
    best = tol;
    for (i = 0; i < e->apt->ns; i++)
        for (end = 0; end < 2; end++) {
            sbx_runway r;
            xy v;
            double c, along, off;
            if (e->apt->s[i].kind != SBX_RUNWAY ||
                sbx_apt_runway(e->apt, end ? e->apt->s[i].name2 : e->apt->s[i].name, &r) != 0)
                continue;
            v = flat(r.threshold, at);
            c = (r.course + 180.0) * DEG;
            along = (v.x * sin(c) + v.y * cos(c)) / FT_PER_NM;
            off = fabs(v.x * cos(c) - v.y * sin(c));
            if (along < 0.5 || along > 40.0 || off > best)
                continue;
            best = off;
            s.at = SBX_AT_FINAL;
            put(s.name, sizeof s.name, end ? e->apt->s[i].name2 : e->apt->s[i].name, NULL, NULL);
            s.nm = floor(along * 10.0 + 0.5) / 10.0;
            s.pos = sbx_offset(r.threshold, sbx_norm360(r.course + 180.0), s.nm);
        }
    if (s.at == SBX_AT_FINAL)
        return s;
    if (was->at == SBX_AT_RADIAL) { /* it stays one */
        sbx_pt c;
        if (sbx_apt_centre(e->apt, &c) == 0) {
            s.nm = floor(sbx_dist_nm(c, at) * 10.0 + 0.5) / 10.0;
            s.bearing = floor(sbx_norm360(sbx_bearing(c, at) + e->apt->magvar) + 0.5);
            if (s.bearing <= 0.0)
                s.bearing = 360.0;
            if (s.nm >= 0.1) {
                s.at = SBX_AT_RADIAL;
                s.pos = sbx_offset(c, sbx_norm360(s.bearing - e->apt->magvar), s.nm);
            }
        }
    }
    return s;
}

aed_spot aed_spot_at(const aed *e, sbx_pt at, double tol, int freely)
{
    sbx_acdef d;
    aed_spot s;
    sbx_acdef_init(&d);
    s = spot_at(e, at, tol, freely, &d);
    sbx_acdef_free(&d);
    return s;
}

int aed_drag(aed *e, sbx_pt at, double tol, int freely)
{
    size_t row = aed_find_id(e, e->grab);
    sbx_acdef *d;
    char why[AED_WHY];
    if (e->drag == AED_D_PAN || e->drag == AED_D_NONE)
        return e->drag;
    if (row >= e->nview || !e->d.e[e->view[row]].is_ac) {
        e->drag = AED_D_NONE;
        return e->drag;
    }
    if (e->drag == AED_D_WAIT) {
        aed_seal(e);
        aed_update(e);
        e->drag = e->grab_turn ? AED_D_TURN : AED_D_MOVE;
    }
    d = &e->d.e[e->view[row]].ac;
    if (e->drag == AED_D_TURN) {
        double h = sbx_norm360(sbx_bearing(d->pos, at) + (e->apt != NULL ? e->apt->magvar : 0.0));
        if (begin(e, T(gui_scenario_undo_turn), K_DRAG) != 0)
            return e->drag;
        if (!freely)
            h = floor(h + 0.5);
        d = &e->d.e[e->view[row]].ac;
        d->heading = h > 0.0 ? h : 360.0;
        touch(e);
        return e->drag;
    }
    if (begin(e, T(gui_scenario_undo_move), K_DRAG) != 0)
        return e->drag;
    e->spot = spot_at(e, at, tol, freely, d);
    if (e->spot.at == SBX_AT_PARKING)
        (void)sbx_place_parking(d, e->apt, e->spot.name, text_lang_now, why, sizeof why);
    else if (e->spot.at == SBX_AT_FINAL)
        (void)sbx_place_final(d, e->apt, e->spot.name, e->spot.nm, text_lang_now, why, sizeof why);
    else if (e->spot.at == SBX_AT_RADIAL)
        (void)sbx_place_radial(d, e->apt, e->spot.bearing, e->spot.nm, d->alt_ft, text_lang_now, why, sizeof why);
    else
        free_place(e, d, at);
    touch(e);
    return e->drag;
}

void aed_release(aed *e)
{
    int was = e->drag;
    e->drag = AED_D_NONE;
    if (was == AED_D_MOVE || was == AED_D_TURN) {
        touch(e);
        aed_seal(e);
    }
}

int aed_cancel(aed *e)
{
    int was = e->drag;
    e->drag = AED_D_NONE;
    if (was == AED_D_MOVE || was == AED_D_TURN) {
        give_up(e);
        return 1;
    }
    if (e->nmark > 0) {
        marks_none(e);
        return 1;
    }
    return 0;
}

/* ---- made by the dozen --------------------------------------------------------------------------------------------- */

int aed_take(aed *e, const sbx_air *made, const char *heading)
{
    sbx_air_entry *v;
    size_t n = 0, i, first;
    char label[AED_LABEL], text[256];
    int rc = -1;
    if (made->n == 0 || (v = calloc(made->n + 1u, sizeof *v)) == NULL)
        return -1;
    if (heading != NULL && heading[0]) {
        put(text, sizeof text, heading, NULL, NULL);
        v[n++].text = text; /* borrowed, as all of them */
    }
    for (i = 0; i < made->n; i++)
        v[n++] = made->e[i];
    i = sbx_air_count(made);
    (void)text_snprintf(label, sizeof label, TN(gui_scenario_undo_add_many, i), (int)i);
    first = e->d.n;
    if (e->sort >= 0)
        aed_sort(e, -1, 0);
    if (begin(e, label, 0) == 0) {
        rc = add_entries(e, first, v, n);
        if (rc != 0) {
            give_up(e);
        } else {
            if (heading != NULL && heading[0] && n > 1) { /* the aircraft are chosen, not what stands above them */
                mark_one(e, first, 0);
                e->cur = aed_row_of(e, first + 1u);
                e->anchor = cur_id(e);
            }
            done(e);
        }
    }
    free(v);
    return rc;
}

/* ---- worked out -------------------------------------------------------------------------------------------------------- */

void aed_update(aed *e)
{
    size_t i;
    if (e->resolved == e->rev && e->resolved_gen == e->apt_gen)
        return;
    if (e->apt != NULL)
        (void)sbx_air_resolve(&e->d, e->apt, NULL);
    else
        for (i = 0; i < e->d.n; i++) {
            sbx_acdef *d = &e->d.e[i].ac;
            if (!e->d.e[i].is_ac)
                continue;
            if (d->at == SBX_AT_POSITION && !d->resolved) /* what is there now, nobody said: the airport will tell */
                sbx_acdef_leave_open(d, (d->have_alt ? 0 : SBX_AC_UNSAID_ALT) | (d->have_speed ? 0 : SBX_AC_UNSAID_SPEED));
            d->resolved = d->at == SBX_AT_POSITION;
        }
    e->resolved = e->rev;
    e->resolved_gen = e->apt_gen;
}

void aed_check(aed *e)
{
    sbx_air doc;
    if (e->checked == e->rev && e->checked_gen == e->apt_gen)
        return;
    sbx_issues_free(&e->issues);
    sbx_issues_init(&e->issues);
    /* as it would be written: with title and airport */
    doc = e->d;
    memcpy(doc.title, e->head.title, sizeof doc.title);
    memcpy(doc.airport, e->head.airport, sizeof doc.airport);
    doc.briefing = e->head.briefing;
    if (e->apt != NULL)
        (void)sbx_air_resolve(&doc, e->apt, &e->issues);
    sbx_air_check(&doc, e->apt, &e->issues);
    e->checked = e->rev;
    e->checked_gen = e->apt_gen;
}

/* The free stand nearest to a place: a surface, or -1. */
static int nearest_stand(const aed *e, sbx_pt at)
{
    size_t i;
    int best = -1;
    double bd = 0.0;
    for (i = 0; e->apt != NULL && i < e->apt->ns; i++) {
        double d;
        if (e->apt->s[i].kind != SBX_PARKING || stand_taken(e, e->apt->s[i].name))
            continue;
        d = sbx_dist_ft(at, e->apt->s[i].pt[0]);
        if (best < 0 || d < bd) {
            best = (int)i;
            bd = d;
        }
    }
    return best;
}

int aed_fix_label(const aed *e, const sbx_issue *i, char *label, size_t cap)
{
    const sbx_acdef *d;
    char z[32];
    int s;
    put(label, cap, "", NULL, NULL);
    if (i->code == SBX_I_AIRPORT && i->surface < 0) {
        if (e->apt == NULL)
            return 0;
        (void)text_snprintf(label, cap, T(gui_scenario_fix_airport), e->apt->icao);
        return 1;
    }
    if (i->surface < 0 || (size_t)i->surface >= e->d.n || !e->d.e[i->surface].is_ac)
        return 0;
    d = &e->d.e[i->surface].ac;
    switch (i->code) {
    case SBX_I_CALLSIGN_TWICE:
        aed_next_callsign(e, d->callsign, z);
        (void)text_snprintf(label, cap, T(gui_scenario_fix_callsign), z);
        return z[0] ? 1 : 2;
    case SBX_I_SAME_SPOT:
    case SBX_I_NO_SURFACE:
        if (d->at == SBX_AT_PARKING) {
            aed_next_stand(e, d->at_name, d->type, z);
        } else {
            s = nearest_stand(e, d->pos);
            put(z, sizeof z, s >= 0 ? e->apt->s[s].name : "", NULL, NULL);
        }
        if (z[0] == '\0') {
            put(label, cap, T(gui_scenario_fix_move), NULL, NULL);
            return 2;
        }
        (void)text_snprintf(label, cap, i->code == SBX_I_SAME_SPOT ? T(gui_scenario_fix_move_to) : T(gui_scenario_fix_put_on), z);
        return 1;
    case SBX_I_BELOW_FIELD: {
        gm_str t;
        if (e->apt == NULL)
            return 0;
        gm_str_init(&t, z, sizeof z);
        put_num(&t, e->apt->field_ft, 1);
        (void)text_snprintf(label, cap, T(gui_scenario_fix_altitude), z);
        return 1;
    }
    case SBX_I_PLACE: put(label, cap, T(gui_scenario_fix_place), NULL, NULL); return 2;
    case SBX_I_CALLSIGN_BAD:
    case SBX_I_SPEED:
    case SBX_I_COMMAND: put(label, cap, T(gui_scenario_fix_change), NULL, NULL); return 2;
    default: return 0;
    }
}

int aed_issue_col(int code)
{
    return code == SBX_I_CALLSIGN_BAD || code == SBX_I_CALLSIGN_TWICE ? AED_C_CALLSIGN : code == SBX_I_COMMAND ? AED_C_DO
                                                                                                             : AED_C_PLACE;
}

static int fix_now(aed *e, const sbx_issue *i)
{
    char label[AED_LABEL], z[32], why[AED_WHY];
    int how = aed_fix_label(e, i, label, sizeof label), s;
    size_t at = (size_t)i->surface;
    sbx_acdef d;
    if (how == 0)
        return -1;
    if (i->code == SBX_I_AIRPORT)
        return aed_set_head(e, AED_F_AIRPORT, e->apt->icao, NULL, 0);
    if (how == 2) {
        aed_go(e, aed_row_of(e, at), aed_issue_col(i->code), 0);
        return 1;
    }
    if (sbx_acdef_copy(&d, &e->d.e[at].ac) != 0)
        return -1;
    switch (i->code) {
    case SBX_I_CALLSIGN_TWICE:
        aed_next_callsign(e, d.callsign, z);
        put(d.callsign, sizeof d.callsign, z, NULL, NULL);
        break;
    case SBX_I_SAME_SPOT:
    case SBX_I_NO_SURFACE:
        if (d.at == SBX_AT_PARKING) {
            aed_next_stand(e, d.at_name, d.type, z);
        } else {
            s = nearest_stand(e, d.pos);
            put(z, sizeof z, s >= 0 ? e->apt->s[s].name : "", NULL, NULL);
        }
        if (sbx_place_parking(&d, e->apt, z, text_lang_now, why, sizeof why) != 0) {
            sbx_acdef_free(&d);
            return -1;
        }
        break;
    case SBX_I_BELOW_FIELD:
        d.alt_ft = e->apt->field_ft;
        if (d.at != SBX_AT_POSITION)
            d.have_alt = 0; /* worked out, it is right */
        break;
    default: sbx_acdef_free(&d); return -1;
    }
    if (begin(e, T(gui_scenario_undo_fix), 0) != 0) {
        sbx_acdef_free(&d);
        return -1;
    }
    put_def(e, at, &d);
    done(e);
    return 0;
}

int aed_fix(aed *e, const sbx_issue *i)
{
    sbx_issue want = *i;
    size_t k;
    aed_seal(e);
    aed_check(e);
    for (k = 0; k < e->issues.n; k++)
        if (e->issues.v[k].code == want.code && strcmp(e->issues.v[k].text, want.text) == 0) {
            want = e->issues.v[k];
            return fix_now(e, &want);
        }
    return -1;
}

static int fix_many(aed *e, int code)
{
    int n = 0, did, round;
    size_t first;
    aed_seal(e);
    first = e->npast;
    for (round = 0; round < 200; round++) { /* one at a time: a stand that is taken now is not free for the next */
        size_t k;
        char z[AED_LABEL];
        did = 0;
        aed_check(e);
        for (k = 0; k < e->issues.n && !did; k++)
            if ((code ? e->issues.v[k].code == code : e->issues.v[k].code != SBX_I_AIRPORT) && aed_fix_label(e, &e->issues.v[k], z, sizeof z) == 1) {
                sbx_issue i = e->issues.v[k];
                did = fix_now(e, &i) == 0;
            }
        if (!did)
            break;
        n++;
    }
    /* one step out of them all: the whole range is taken back and done again as one */
    if (e->npast > first + 1u) {
        sbx_air after;
        unsigned *ids = malloc((e->d.n + 1u) * sizeof *ids);
        size_t m = e->d.n;
        if (ids != NULL && sbx_air_copy(&after, &e->d) == 0) {
            memcpy(ids, e->id, m * sizeof *ids);
            while (e->npast > first && aed_undo(e) == 0)
                ;
            if (begin(e, T(gui_scenario_undo_fix_many), 0) == 0) {
                size_t shown = e->nview, nsel;
                unsigned *order = view_ids(e), *sel = marked_ids(e, &nsel);
                if (splice(e, 0, e->d.n, after.e, ids, m) == 0) {
                    view_again(e, order, order != NULL ? shown : 0);
                    if (sel != NULL)
                        mark_ids(e, sel, nsel);
                }
                free(order);
                free(sel);
                done(e);
            }
            sbx_air_free(&after);
        }
        free(ids);
    }
    return n;
}

int aed_fix_all(aed *e) { return fix_many(e, 0); }
int aed_fix_kind(aed *e, int code) { return code > 0 ? fix_many(e, code) : -1; }
