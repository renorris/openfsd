/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Scenarios: the document, and TWRTrainer's aircraft files (.air). Places and
 * checks are in place.c. */
#include "sweatbox/air.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sweatbox/nformat.h"
#include "sweatbox/types.h"
#include "text/sweatbox.h"

#define DELAY_MAX 86400

/* ---- the document ---------------------------------------------------------- */

#define NEW_TYPE "C172"
#define NEW_ENGINE 'P'
#define NEW_RULES 'V'

void sbx_acdef_init(sbx_acdef *d)
{
    memset(d, 0, sizeof *d);
    sbxt_copy(d->type, sizeof d->type, slice_cstr(NEW_TYPE));
    d->engine = NEW_ENGINE;
    d->rules = NEW_RULES;
    d->squawk = 1200;
    d->mode = 'S';
    d->heading = 360;
}

void sbx_acdef_free(sbx_acdef *d)
{
    size_t i;
    for (i = 0; i < d->ncmd; i++)
        free(d->cmd[i]);
    free(d->extra);
    d->ncmd = 0;
    d->extra = NULL;
}

int sbx_acdef_copy(sbx_acdef *dst, const sbx_acdef *src)
{
    size_t i;
    *dst = *src;
    dst->ncmd = 0;
    dst->extra = NULL;
    for (i = 0; i < src->ncmd; i++) {
        dst->cmd[i] = sbxt_dup(src->cmd[i], strlen(src->cmd[i]));
        if (dst->cmd[i] == NULL)
            goto fail;
        dst->ncmd++;
    }
    if (src->extra != NULL && (dst->extra = sbxt_dup(src->extra, strlen(src->extra))) == NULL)
        goto fail;
    return 0;
fail:
    sbx_acdef_free(dst);
    return -1;
}

int sbx_acdef_unsaid(const sbx_acdef *d, int what)
{
    what &= d->unsaid & SBX_AC_UNSAID;
    if ((what & SBX_AC_UNSAID_ALT) && (d->at != SBX_AT_POSITION || d->alt_ft != d->unsaid_alt_ft))
        what &= ~SBX_AC_UNSAID_ALT;
    if ((what & SBX_AC_UNSAID_SPEED) && (d->at != SBX_AT_POSITION || d->speed_kt != d->unsaid_speed_kt))
        what &= ~SBX_AC_UNSAID_SPEED;
    if ((what & SBX_AC_UNSAID_TYPE) && strcmp(d->type, NEW_TYPE) != 0)
        what &= ~SBX_AC_UNSAID_TYPE;
    if ((what & SBX_AC_UNSAID_ENGINE) && (d->engine != NEW_ENGINE || sbx_type_find(d->type) != NULL))
        what &= ~SBX_AC_UNSAID_ENGINE;
    if ((what & SBX_AC_UNSAID_RULES) && (d->rules != NEW_RULES || !nf_filed(d)))
        what &= ~SBX_AC_UNSAID_RULES;
    return what;
}

void sbx_acdef_leave_open(sbx_acdef *d, int what)
{
    d->unsaid |= what & (SBX_AC_UNSAID_ALT | SBX_AC_UNSAID_SPEED);
    if (what & SBX_AC_UNSAID_ALT)
        d->unsaid_alt_ft = d->alt_ft;
    if (what & SBX_AC_UNSAID_SPEED)
        d->unsaid_speed_kt = d->speed_kt;
}

int sbx_acdef_add_cmd(sbx_acdef *d, const char *line)
{
    char text[SBX_LINE_MAX + 1];
    slice s = sbxt_trim(slice_cstr(line));
    if (d->ncmd >= SBX_AIR_MAX_DO || s.n == 0 || s.n > SBX_LINE_MAX)
        return -1;
    sbxt_copy(text, sizeof text, s);
    d->cmd[d->ncmd] = sbxt_dup(text, strlen(text));
    if (d->cmd[d->ncmd] == NULL)
        return -1;
    d->ncmd++;
    return 0;
}

void sbx_acdef_remove_cmd(sbx_acdef *d, size_t i)
{
    if (i >= d->ncmd)
        return;
    free(d->cmd[i]);
    memmove(&d->cmd[i], &d->cmd[i + 1u], (d->ncmd - i - 1u) * sizeof *d->cmd);
    d->ncmd--;
}

static int same_num(double a, double b) { return sbxt_round(a, SBX_DEC_NUM) == sbxt_round(b, SBX_DEC_NUM); }

/* Did somebody give the altitude (speed) of a position? */
static int said(const sbx_acdef *d, int have, int what) { return (d->resolved || have) && !sbx_acdef_unsaid(d, what); }

static int same_place(const sbx_acdef *a, const sbx_acdef *b)
{
    if (a->at != b->at || strcmp(a->at_airport, b->at_airport) != 0)
        return 0;
    if (a->at == SBX_AT_POSITION) {
        sbx_pt p = sbxt_round_pt(a->pos), q = sbxt_round_pt(b->pos);
        int alt = said(a, a->have_alt, SBX_AC_UNSAID_ALT), spd = said(a, a->have_speed, SBX_AC_UNSAID_SPEED);
        if (p.lat != q.lat || p.lon != q.lon || !same_num(a->heading, b->heading) ||
            alt != said(b, b->have_alt, SBX_AC_UNSAID_ALT) || spd != said(b, b->have_speed, SBX_AC_UNSAID_SPEED))
            return 0;
        return (!alt || same_num(a->alt_ft, b->alt_ft)) && (!spd || same_num(a->speed_kt, b->speed_kt));
    }
    if (a->at != SBX_AT_RADIAL && sbxt_icmp(a->at_name, b->at_name) != 0)
        return 0;
    if (a->at == SBX_AT_PARKING)
        return a->have_heading == b->have_heading && (!a->have_heading || same_num(a->heading, b->heading));
    if (sbxt_round(a->at_nm, SBX_DEC_NM) != sbxt_round(b->at_nm, SBX_DEC_NM) ||
        (a->at == SBX_AT_RADIAL && !same_num(a->at_bearing, b->at_bearing)))
        return 0;
    return a->have_alt == b->have_alt && a->have_speed == b->have_speed &&
           (!a->have_alt || same_num(a->alt_ft, b->alt_ft)) && (!a->have_speed || same_num(a->speed_kt, b->speed_kt));
}

static int same_ac(const sbx_acdef *a, const sbx_acdef *b)
{
    const int words = SBX_AC_UNSAID_TYPE | SBX_AC_UNSAID_ENGINE | SBX_AC_UNSAID_RULES;
    size_t i;
    if (strcmp(a->callsign, b->callsign) != 0 || strcmp(a->type, b->type) != 0 || a->engine != b->engine ||
        a->rules != b->rules || strcmp(a->dep, b->dep) != 0 || strcmp(a->arr, b->arr) != 0 ||
        a->cruise_ft != b->cruise_ft || strcmp(a->route, b->route) != 0 || strcmp(a->remarks, b->remarks) != 0 ||
        a->squawk != b->squawk || a->mode != b->mode || a->delay_s != b->delay_s || a->ncmd != b->ncmd ||
        strcmp(a->note, b->note) != 0 || !sbxt_same(a->extra, b->extra) ||
        sbx_acdef_unsaid(a, words) != sbx_acdef_unsaid(b, words))
        return 0;
    for (i = 0; i < a->ncmd; i++)
        if (strcmp(a->cmd[i], b->cmd[i]) != 0)
            return 0;
    return same_place(a, b);
}

void sbx_air_init(sbx_air *a) { memset(a, 0, sizeof *a); }

static void entry_free(sbx_air_entry *e)
{
    if (e->is_ac)
        sbx_acdef_free(&e->ac);
    free(e->text);
    free(e->extra);
}

static void apt_drop(sbx_apt *a)
{
    if (a != NULL)
        sbx_apt_free(a);
    free(a);
}

static void more_free(sbx_air_airport *m)
{
    apt_drop(m->layout);
    free(m->top);
    free(m->extra);
}

void sbx_air_free(sbx_air *a)
{
    size_t i;
    for (i = 0; i < a->nmore; i++)
        more_free(&a->more[i]);
    for (i = 0; i < a->n; i++)
        entry_free(&a->e[i]);
    free(a->e);
    free(a->briefing);
    free(a->extra);
    apt_drop(a->own_airport);
    sbx_air_init(a);
}

/* Room for one entry before `at`, all zero. NULL: full, or no memory. */
static sbx_air_entry *open_entry(sbx_air *a, size_t at)
{
    if (a->n >= SBX_AIR_MAX_ENTRIES || at > a->n)
        return NULL;
    if (a->n == a->cap) {
        size_t cap = a->cap ? 2u * a->cap : 16u;
        sbx_air_entry *e = realloc(a->e, cap * sizeof *e);
        if (e == NULL)
            return NULL;
        a->e = e;
        a->cap = cap;
    }
    memmove(&a->e[at + 1u], &a->e[at], (a->n - at) * sizeof *a->e);
    memset(&a->e[at], 0, sizeof *a->e);
    a->n++;
    return &a->e[at];
}

int sbx_air_insert(sbx_air *a, size_t at, const sbx_acdef *d)
{
    sbx_acdef copy; /* first: d may be one of a's own */
    sbx_air_entry *e;
    if (sbx_acdef_copy(&copy, d) != 0)
        return -1;
    e = open_entry(a, at);
    if (e == NULL) {
        sbx_acdef_free(&copy);
        return -1;
    }
    e->is_ac = 1;
    e->ac = copy;
    return 0;
}

int sbx_air_insert_text(sbx_air *a, size_t at, const char *text)
{
    char *t = sbxt_dup(text, strlen(text));
    sbx_air_entry *e = t != NULL ? open_entry(a, at) : NULL;
    if (e == NULL) {
        free(t);
        return -1;
    }
    e->text = t;
    return 0;
}

void sbx_air_remove(sbx_air *a, size_t i)
{
    if (i >= a->n)
        return;
    entry_free(&a->e[i]);
    memmove(&a->e[i], &a->e[i + 1u], (a->n - i - 1u) * sizeof *a->e);
    a->n--;
}

int sbx_air_move(sbx_air *a, size_t from, size_t to)
{
    sbx_air_entry e;
    if (from >= a->n || to >= a->n)
        return -1;
    e = a->e[from];
    if (from < to)
        memmove(&a->e[from], &a->e[from + 1u], (to - from) * sizeof *a->e);
    else
        memmove(&a->e[to + 1u], &a->e[to], (from - to) * sizeof *a->e);
    a->e[to] = e;
    return 0;
}

void sbx_sid_stem(const char *id, char out[SBX_SID_STEM + 1])
{
    size_t i, n = strlen(id);
    out[0] = '\0';
    if (n > SBX_SID_STEM + 2u)
        return;
    for (i = 0; i < n; i++) {
        char c = sbxt_up(id[i]);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9' && i > 0)))
            return;
    }
    n = strcspn(id, "0123456789");
    if (n > SBX_SID_STEM)
        return;
    for (i = 0; i < n; i++)
        out[i] = sbxt_up(id[i]);
    out[n] = '\0';
}

static int set_top(sbx_air_top *top, size_t *n, const char *sid, int ft)
{
    char stem[SBX_SID_STEM + 1];
    size_t i;
    sbx_sid_stem(sid, stem);
    for (i = 0; i < *n && strcmp(top[i].sid, stem) != 0; i++)
        ;
    if (stem[0] == '\0' || i == SBX_TOPS_MAX)
        return -1;
    if (i == *n)
        ++*n;
    memcpy(top[i].sid, stem, sizeof stem);
    top[i].ft = ft;
    return 0;
}

int sbx_air_set_top(sbx_air *a, const char *sid, int ft) { return set_top(a->top, &a->ntop, sid, ft); }

/* ---- several airports ------------------------------------------------------------ */

int sbx_icao_ok(const char *icao)
{
    size_t i;
    for (i = 0; icao[i] != '\0'; i++) {
        char c = sbxt_up(icao[i]);
        if (i == 7u || !((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')))
            return 0;
    }
    return i > 0;
}

sbx_air_airport *sbx_air_more(sbx_air *a, const char *icao)
{
    sbx_air_airport *m;
    size_t i;
    if (!sbx_icao_ok(icao) || sbxt_icmp(icao, a->airport) == 0)
        return NULL;
    for (i = 0; i < a->nmore; i++)
        if (sbxt_icmp(icao, a->more[i].icao) == 0)
            return &a->more[i];
    if (a->nmore == sizeof a->more / sizeof a->more[0])
        return NULL;
    m = &a->more[a->nmore++];
    memset(m, 0, sizeof *m);
    sbxt_copy_up(m->icao, sizeof m->icao, slice_cstr(icao));
    return m;
}

void sbx_air_more_remove(sbx_air *a, size_t i)
{
    if (i >= a->nmore)
        return;
    more_free(&a->more[i]);
    a->nmore--;
    memmove(&a->more[i], &a->more[i + 1u], (a->nmore - i) * sizeof a->more[0]);
}

int sbx_air_more_top(sbx_air_airport *m, const char *sid, int ft)
{
    if (m->top == NULL && (m->top = calloc(SBX_TOPS_MAX, sizeof *m->top)) == NULL)
        return -1;
    return set_top(m->top, &m->ntop, sid, ft);
}

size_t sbx_air_airports(const sbx_air *a, char out[SBX_SIM_FIELDS][SBX_NAME_MAX + 1])
{
    size_t n = 0, i, k;
    if (a->airport[0] != '\0')
        memcpy(out[n++], a->airport, sizeof out[0]);
    for (i = 0; i < a->nmore + a->n && n < SBX_SIM_FIELDS; i++) {
        const char *icao = i < a->nmore ? a->more[i].icao : a->e[i - a->nmore].is_ac ? a->e[i - a->nmore].ac.at_airport : "";
        for (k = 0; k < n && sbxt_icmp(out[k], icao) != 0; k++)
            ;
        if (icao[0] != '\0' && k == n)
            sbxt_copy(out[n++], sizeof out[0], slice_cstr(icao));
    }
    return n;
}

static int copy_more(sbx_air_airport *to, const sbx_air_airport *m)
{
    memcpy(to->icao, m->icao, sizeof to->icao);
    to->alone = m->alone;
    if (m->extra != NULL && (to->extra = sbxt_dup(m->extra, strlen(m->extra))) == NULL)
        return -1;
    if (m->ntop > 0) {
        if ((to->top = calloc(SBX_TOPS_MAX, sizeof *to->top)) == NULL)
            return -1;
        memcpy(to->top, m->top, m->ntop * sizeof *to->top);
        to->ntop = m->ntop;
    }
    if (m->layout == NULL)
        return 0;
    if ((to->layout = malloc(sizeof *to->layout)) != NULL && sbx_apt_copy(to->layout, m->layout) == 0)
        return 0;
    free(to->layout);
    to->layout = NULL;
    return -1;
}

static int same_tops(const sbx_air_top *a, size_t na, const sbx_air_top *b, size_t nb)
{
    size_t i;
    for (i = 0; i < na && na == nb; i++)
        if (strcmp(a[i].sid, b[i].sid) != 0 || a[i].ft != b[i].ft)
            return 0;
    return na == nb;
}

static int same_more(const sbx_air_airport *a, const sbx_air_airport *b)
{
    return strcmp(a->icao, b->icao) == 0 && a->alone == b->alone && sbxt_same(a->extra, b->extra) && same_tops(a->top, a->ntop, b->top, b->ntop) &&
           (a->layout == NULL) == (b->layout == NULL) && (a->layout == NULL || sbx_apt_equal(a->layout, b->layout));
}

/* ---------------------------------------------------------------------------------- */

size_t sbx_air_count(const sbx_air *a)
{
    size_t i, n = 0;
    for (i = 0; i < a->n; i++)
        n += a->e[i].is_ac != 0;
    return n;
}

int sbx_air_copy(sbx_air *dst, const sbx_air *src)
{
    size_t i;
    sbx_air_init(dst);
    memcpy(dst->title, src->title, sizeof dst->title);
    memcpy(dst->airport, src->airport, sizeof dst->airport);
    memcpy(dst->top, src->top, sizeof dst->top);
    dst->ntop = src->ntop;
    if ((src->briefing != NULL && (dst->briefing = sbxt_dup(src->briefing, strlen(src->briefing))) == NULL) ||
        (src->extra != NULL && (dst->extra = sbxt_dup(src->extra, strlen(src->extra))) == NULL))
        goto fail;
    if (src->own_airport != NULL) {
        dst->own_airport = malloc(sizeof *dst->own_airport);
        if (dst->own_airport == NULL)
            goto fail;
        if (sbx_apt_copy(dst->own_airport, src->own_airport) != 0) {
            free(dst->own_airport);
            dst->own_airport = NULL;
            goto fail;
        }
    }
    for (i = 0; i < src->nmore; i++) {
        dst->nmore++;
        if (copy_more(&dst->more[i], &src->more[i]) != 0)
            goto fail;
    }
    for (i = 0; i < src->n; i++) {
        const sbx_air_entry *e = &src->e[i];
        if ((e->is_ac ? sbx_air_insert(dst, i, &e->ac) : sbx_air_insert_text(dst, i, e->text ? e->text : "")) != 0)
            goto fail;
        dst->e[i].line = e->line;
        if (e->extra != NULL && (dst->e[i].extra = sbxt_dup(e->extra, strlen(e->extra))) == NULL)
            goto fail;
    }
    return 0;
fail:
    sbx_air_free(dst);
    return -1;
}

int sbx_air_equal(const sbx_air *a, const sbx_air *b)
{
    size_t i;
    if (!same_tops(a->top, a->ntop, b->top, b->ntop) || a->nmore != b->nmore)
        return 0;
    for (i = 0; i < a->nmore; i++)
        if (!same_more(&a->more[i], &b->more[i]))
            return 0;
    if (a->n != b->n || strcmp(a->title, b->title) != 0 || strcmp(a->airport, b->airport) != 0 ||
        !sbxt_same(a->briefing, b->briefing) || !sbxt_same(a->extra, b->extra) ||
        (a->own_airport == NULL) != (b->own_airport == NULL) ||
        (a->own_airport != NULL && !sbx_apt_equal(a->own_airport, b->own_airport)))
        return 0;
    for (i = 0; i < a->n; i++) {
        const sbx_air_entry *x = &a->e[i], *y = &b->e[i];
        if (x->is_ac != y->is_ac || 
            (x->is_ac ? !same_ac(&x->ac, &y->ac) : !sbxt_same(x->text, y->text) || !sbxt_same(x->extra, y->extra)))
            return 0;
    }
    return 1;
}

/* ---- reading an .air -------------------------------------------------------- */

typedef struct {
    sbx_air *a;
    sbx_issues *is;
    text_lang lang;
    int line, full;
    int odd, odd_line;
    buf text;                /* comment lines not yet an entry */
    int text_line, have_text;
    sbx_acdef add;           /* additions for the next aircraft: only delay_s and cmd */
    int have_add;
} reader;

/* The comment is over: an entry of its own, without empty lines around it. */
static void flush_text(reader *r)
{
    sbx_air_entry *e;
    if (!r->have_text)
        return;
    r->have_text = 0;
    while (r->text.len > 0 && r->text.p[r->text.len - 1u] == '\n')
        r->text.len--;
    if (r->text.len == 0 && !r->text.err)
        return;
    buf_putc(&r->text, '\0');
    e = r->text.err ? NULL : open_entry(r->a, r->a->n);
    if (e == NULL) {
        r->full = 1;
    } else {
        e->line = r->text_line;
        e->text = sbxt_dup(r->text.p, r->text.len - 1u);
        if (e->text == NULL) {
            r->a->n--;
            r->full = 1;
        }
    }
    buf_reset(&r->text);
}

static void add_text(reader *r, slice s)
{
    if (!r->have_text && s.n == 0)
        return;
    if (!r->have_text)
        r->text_line = r->line;
    r->have_text = 1;
    buf_put_slice(&r->text, s);
    buf_putc(&r->text, '\n');
}

static void odd(reader *r)
{
    if (r->odd_line != r->line)
        r->odd++;
    if (r->odd == 1)
        r->odd_line = r->line;
}

enum { ADD_NONE, ADD_DELAY, ADD_DO };

/* Is the comment s ("@ delay=120") one of our additions, and what does it say? */
static int addition(slice s, slice *value)
{
    slice key;
    const char *eq;
    if (s.n == 0 || s.p[0] != '@')
        return ADD_NONE;
    s = sbxt_trim(slice_drop(s, 1));
    eq = s.n > 0 ? memchr(s.p, '=', s.n) : NULL;
    if (eq == NULL)
        return ADD_NONE;
    key = sbxt_trim(slice_make(s.p, (size_t)(eq - s.p)));
    *value = sbxt_trim(slice_drop(s, (size_t)(eq - s.p) + 1u));
    return sbxt_ieq(key, "delay") ? ADD_DELAY : sbxt_ieq(key, "do") ? ADD_DO : ADD_NONE;
}

/* 1: it was one. */
static int read_addition(reader *r, slice s)
{
    char line[SBX_LINE_MAX + 1];
    slice v;
    switch (addition(s, &v)) {
    case ADD_DELAY:
        if (slice_to_int(v, 0, DELAY_MAX, &r->add.delay_s) != 0) {
            sbx_issue_add(r->is, SBX_ERROR, r->line, -1, -1, TL(r->lang, sweatbox_air_read_delay), DELAY_MAX);
            return 0;
        }
        break;
    case ADD_DO:
        if (v.n == 0) {
            sbx_issue_add(r->is, SBX_ERROR, r->line, -1, -1, TL(r->lang, sweatbox_air_read_no_command));
            return 0;
        }
        if (v.n > SBX_LINE_MAX) {
            sbx_issue_add(r->is, SBX_ERROR, r->line, -1, -1, TL(r->lang, sweatbox_air_read_command_long), SBX_LINE_MAX);
            return 0;
        }
        if (r->add.ncmd >= SBX_AIR_MAX_DO) {
            sbx_issue_add(r->is, SBX_ERROR, r->line, -1, -1, TL(r->lang, sweatbox_air_read_too_many_commands),
                          SBX_AIR_MAX_DO);
            return 0;
        }
        sbxt_copy(line, sizeof line, v);
        if (sbx_acdef_add_cmd(&r->add, line) != 0)
            r->full = 1;
        break;
    default: return 0;
    }
    r->have_add = 1;
    return 1;
}

/* The number a field begins with, as Visual Basic's Val reads it; *rest: what
 * follows. 0, or -1 without a number. */
static int leading_number(slice s, double *out, slice *rest)
{
    size_t i = 0, digits = 0;
    s = sbxt_trim(s);
    if (i < s.n && (s.p[i] == '-' || s.p[i] == '+'))
        i++;
    for (; i < s.n && ((s.p[i] >= '0' && s.p[i] <= '9') || s.p[i] == '.'); i++)
        digits += s.p[i] != '.';
    *rest = sbxt_trim(slice_drop(s, i));
    if (digits == 0 || slice_to_double(slice_make(s.p, i), out) != 0)
        return -1;
    return 0;
}

/* A whole number in lo..hi from field s. */
static int whole(reader *r, slice s, double lo, double hi, double *out)
{
    slice rest;
    double d;
    if (leading_number(s, &d, &rest) != 0 || !(d >= lo && d <= hi))
        return -1;
    if (rest.n > 0 || d != floor(d))
        odd(r);
    *out = floor(d + 0.5);
    return 0;
}

static int valid_callsign(const char *s)
{
    size_t n = strlen(s);
    return n >= 2 && n <= SBX_CALLSIGN_MAX && strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == n;
}

#define FIELDS 16

/* A field, copied into the aircraft; a text says so when it was too long. */
#define FIELD(was_cut, text)                                                                 \
    do {                                                                                     \
        if (was_cut)                                                                         \
            sbx_issue_add(r->is, SBX_WARN, r->line, (int)r->a->n, -1, TL(r->lang, text), cs); \
    } while (0)
/* The line cannot be used. */
#define REFUSE(text)                                                                                              \
    do {                                                                                                          \
        sbx_issue_add(r->is, SBX_ERROR, r->line, -1, -1, TL(r->lang, text), sbxt_quote(all, quoted, sizeof quoted)); \
        return -1;                                                                                                \
    } while (0)

/* One aircraft. 0, or -1 when the line cannot be used: that was said. */
static int read_aircraft(reader *r, slice line, sbx_acdef *d)
{
    slice f[FIELDS], rest, s, all = line;
    char cs[2 * SBX_CALLSIGN_MAX], quoted[48];
    size_t n, i, k;
    double v;
    for (n = 0; n + 1u < FIELDS; n++) {
        const char *colon = line.n > 0 ? memchr(line.p, ':', line.n) : NULL;
        if (colon == NULL)
            break;
        f[n] = sbxt_trim(slice_make(line.p, (size_t)(colon - line.p)));
        line = slice_drop(line, (size_t)(colon - line.p) + 1u);
    }
    f[n++] = sbxt_trim(line);
    if (n != FIELDS)
        REFUSE(sweatbox_air_read_bad_fields);
    for (i = k = 0; i < f[0].n && k + 1u < sizeof cs; i++)
        if (f[0].p[i] != ' ' && f[0].p[i] != '\t')
            cs[k++] = sbxt_up(f[0].p[i]);
    cs[k] = '\0';
    if (!valid_callsign(cs))
        REFUSE(sweatbox_air_read_bad_callsign);
    if (k != f[0].n)
        sbx_issue_add(r->is, SBX_WARN, r->line, (int)r->a->n, -1, TL(r->lang, sweatbox_air_read_callsign_blank), cs);
    memcpy(d->callsign, cs, k + 1u);
    FIELD(sbxt_copy_up(d->type, sizeof d->type, f[1]), sweatbox_air_read_cut_type);
    if (f[2].n != 1 || memchr("PTJH", sbxt_up(f[2].p[0]), 4) == NULL)
        REFUSE(sweatbox_air_read_bad_engine);
    d->engine = sbxt_up(f[2].p[0]);
    if (f[3].n != 1 || memchr("VIDS", sbxt_up(f[3].p[0]), 4) == NULL)
        REFUSE(sweatbox_air_read_bad_rules);
    d->rules = sbxt_up(f[3].p[0]);
    FIELD(sbxt_copy_up(d->dep, sizeof d->dep, f[4]), sweatbox_air_read_cut_departure);
    FIELD(sbxt_copy_up(d->arr, sizeof d->arr, f[5]), sweatbox_air_read_cut_destination);
    s = f[6];
    if (sbxt_iprefix(s, "fl")) {
        odd(r);
        if (whole(r, slice_drop(s, 2), 0, 1000, &v) != 0)
            REFUSE(sweatbox_air_read_bad_cruise);
        d->cruise_ft = (int)v * 100;
    } else if (s.n == 0) {
        odd(r);
    } else if (whole(r, s, 0, 100000, &v) != 0) { /* "NONE" */
        char q[48];
        sbx_issue_add(r->is, SBX_WARN, r->line, (int)r->a->n, -1, TL(r->lang, sweatbox_air_read_cruise_none), cs,
                      sbxt_quote(s, q, sizeof q));
    } else {
        d->cruise_ft = (int)v;
    }
    FIELD(sbxt_copy(d->route, sizeof d->route, f[7]), sweatbox_air_read_cut_route);
    FIELD(sbxt_copy(d->remarks, sizeof d->remarks, f[8]), sweatbox_air_read_cut_remarks);
    if (f[9].n == 0 || f[9].n > 4 || slice_to_int(f[9], 0, 9999, &d->squawk) != 0)
        REFUSE(sweatbox_air_read_bad_squawk);
    if (f[9].n != 4)
        odd(r);
    if (f[10].n != 1 || memchr("NS", sbxt_up(f[10].p[0]), 2) == NULL)
        REFUSE(sweatbox_air_read_bad_mode);
    d->mode = sbxt_up(f[10].p[0]);
    if (leading_number(f[11], &d->pos.lat, &rest) != 0 || rest.n > 0 || !(fabs(d->pos.lat) <= 90) ||
        leading_number(f[12], &d->pos.lon, &rest) != 0 || rest.n > 0 || !(fabs(d->pos.lon) <= 180))
        REFUSE(sweatbox_air_read_bad_position);
    d->pos = sbxt_round_pt(d->pos);
    if (whole(r, f[13], -2000, 100000, &d->alt_ft) != 0)
        REFUSE(sweatbox_air_read_bad_altitude);
    if (whole(r, f[14], 0, 2000, &d->speed_kt) != 0)
        REFUSE(sweatbox_air_read_bad_speed);
    if (leading_number(f[15], &v, &rest) != 0 || !(v >= 0 && v <= 360))
        REFUSE(sweatbox_air_read_bad_heading);
    d->heading = floor(v + 0.5);
    if (d->heading < 1)
        d->heading = 360;
    if (rest.n > 0 && rest.p[0] == ';')
        rest = sbxt_trim(slice_drop(rest, 1));
    else if (rest.n > 0)
        odd(r);
    FIELD(sbxt_copy(d->note, sizeof d->note, rest), sweatbox_air_read_cut_note);
    d->have_alt = d->have_speed = d->resolved = 1;
    return 0;
}

static void read_line(reader *r, slice raw)
{
    slice line = sbxt_trim(raw);
    sbx_air_entry *e;
    sbx_acdef d;
    if (line.n == 0) {
        flush_text(r);
        return;
    }
    if (line.p[0] == ';') {
        slice s = sbxt_comment(line);
        if (line.n < 2 || line.p[1] != '@' || !read_addition(r, s))
            add_text(r, s);
        return;
    }
    sbx_acdef_init(&d);
    if (read_aircraft(r, line, &d) != 0) {
        add_text(r, line);
        return;
    }
    flush_text(r);
    e = r->full ? NULL : open_entry(r->a, r->a->n);
    if (e == NULL) {
        r->full = 1;
        return;
    }
    d.delay_s = r->add.delay_s;
    memcpy(d.cmd, r->add.cmd, sizeof d.cmd); /* they are its now */
    d.ncmd = r->add.ncmd;
    sbx_acdef_init(&r->add);
    r->have_add = 0;
    e->is_ac = 1;
    e->line = r->line;
    e->ac = d;
}

int sbx_air_read(slice text, sbx_air *a, sbx_issues *issues)
{
    reader r;
    slice rest, line;
    size_t n;
    char *mem;
    sbx_air_init(a);
    mem = sbxt_load(text, SBX_FILE_MAX, &n, issues);
    if (mem == NULL)
        return -1;
    memset(&r, 0, sizeof r);
    r.a = a;
    r.is = issues;
    r.lang = sbx_issues_lang(issues);
    buf_init(&r.text, 4u * SBX_FILE_MAX);
    sbx_acdef_init(&r.add);
    rest = slice_make(mem, n);
    while (!r.full && sbxt_line(&rest, &line)) {
        r.line++;
        read_line(&r, line);
    }
    if (r.have_add && !r.full) {
        size_t i;
        sbx_issue_add(issues, SBX_WARN, r.line, -1, -1, TL(r.lang, sweatbox_air_read_nothing_after));
        for (i = 0; i < r.add.ncmd; i++) {
            add_text(&r, slice_cstr(r.add.cmd[i]));
        }
    }
    if (!r.full)
        flush_text(&r);
    if (r.full)
        sbx_issue_add(issues, SBX_ERROR, r.line, -1, -1,
                      a->n >= SBX_AIR_MAX_ENTRIES ? TL(r.lang, sweatbox_air_read_too_many) :
                                                    TL(r.lang, sweatbox_air_read_no_memory), SBX_AIR_MAX_ENTRIES);
    if (r.odd > 0)
        sbx_issue_add(issues, SBX_WARN, r.odd_line, -1, -1, TNL(r.lang, sweatbox_file_odd_lines, r.odd), r.odd, r.odd_line);
    sbx_acdef_free(&r.add);
    buf_free(&r.text);
    free(mem);
    return 0;
}

/* ---- writing an .air ---------------------------------------------------------- */

#define EOL "\r\n"

/* Text of a field: no colon, no control characters. Returns 1 when it had to change. */
static int put_field(buf *b, const char *s)
{
    int changed = 0;
    for (; *s; s++) {
        int bad = *s == ':' || (unsigned char)*s < 0x20;
        buf_putc(b, bad ? ' ' : *s);
        changed |= bad;
    }
    buf_putc(b, ':');
    return changed;
}

static void put_whole(buf *b, double v)
{
    buf_put_i64(b, (long long)floor(v + 0.5));
}

static int put_aircraft(const sbx_acdef *d, buf *b)
{
    double hdg = floor(d->heading + 0.5);
    int changed;
    if (!(d->alt_ft > -100000 && d->alt_ft < 1000000 && d->speed_kt >= 0 && d->speed_kt < 100000 && hdg >= 0 &&
          hdg <= 360 && fabs(d->pos.lat) <= 90 && fabs(d->pos.lon) <= 180) || d->squawk < 0 || d->squawk > 9999) {
        b->err = 1;
        return 0;
    }
    changed = put_field(b, d->callsign);
    changed |= put_field(b, d->type);
    buf_putc(b, d->engine);
    buf_putc(b, ':');
    buf_putc(b, d->rules);
    buf_putc(b, ':');
    changed |= put_field(b, d->dep);
    changed |= put_field(b, d->arr);
    buf_put_i64(b, d->cruise_ft);
    buf_putc(b, ':');
    changed |= put_field(b, d->route);
    changed |= put_field(b, d->remarks);
    buf_putc(b, (char)('0' + d->squawk / 1000));
    buf_putc(b, (char)('0' + d->squawk / 100 % 10));
    buf_putc(b, (char)('0' + d->squawk / 10 % 10));
    buf_putc(b, (char)('0' + d->squawk % 10));
    buf_putc(b, ':');
    buf_putc(b, d->mode);
    buf_putc(b, ':');
    sbxt_put_num(b, d->pos.lat, 5, SBX_DEC_PT);
    buf_putc(b, ':');
    sbxt_put_num(b, d->pos.lon, 5, SBX_DEC_PT);
    buf_putc(b, ':');
    put_whole(b, d->alt_ft);
    buf_putc(b, ':');
    put_whole(b, d->speed_kt);
    buf_putc(b, ':');
    put_whole(b, hdg < 1 ? 360 : hdg);
    return changed;
}

int sbx_acdef_write(const sbx_acdef *d, buf *out)
{
    size_t start = out->len;
    if (!d->resolved)
        return -1;
    put_aircraft(d, out);
    if (!out->err)
        return 0;
    if (out->len > start)
        out->len = start;
    return -1;
}

/* A comment, so that no line of it is taken for one of our additions. */
static void put_text(buf *b, const char *text)
{
    slice rest = slice_cstr(text), line, v;
    while (sbxt_line(&rest, &line)) {
        if (line.n > 0 && line.p[0] == '@' && addition(line, &v) == ADD_NONE) {
            buf_putc(b, ';'); /* of a later version: as it was */
            buf_put_slice(b, line);
            buf_puts(b, EOL);
        } else {
            sbxt_put_comment_line(b, line, EOL);
        }
    }
}

typedef struct {
    int callsign, airport, below, named, extra, changed, no_alt;
    const char *first_callsign, *first_airport;
} losses;

static void look_at(const sbx_acdef *d, losses *l)
{
    size_t n = strlen(d->callsign), dep = strlen(d->dep), arr = strlen(d->arr);
    if ((n < 4 || n > 7) && l->callsign++ == 0)
        l->first_callsign = d->callsign;
    if ((dep < 3 || dep > 5 || arr < 3 || arr > 5) && l->airport++ == 0)
        l->first_airport = d->callsign;
    l->below += d->alt_ft < 0;
    l->no_alt += !(d->unsaid & SBX_AC_WORKED_OUT) && sbx_acdef_unsaid(d, SBX_AC_UNSAID_ALT) != 0;
    l->named += d->at != SBX_AT_POSITION || d->at_airport[0] != '\0';
    l->extra += d->extra != NULL;
}

int sbx_air_write(const sbx_air *a, buf *out, sbx_issues *lost)
{
    text_lang lang = sbx_issues_lang(lost);
    size_t i, k, start = out->len;
    int layouts = a->own_airport != NULL, tops = a->ntop > 0;
    losses l;
    memset(&l, 0, sizeof l);
    for (i = 0; i < a->nmore; i++) {
        layouts |= a->more[i].layout != NULL;
        tops |= a->more[i].ntop > 0;
        l.extra += a->more[i].extra != NULL;
    }
    for (i = 0; i < a->n; i++) {
        if (a->e[i].is_ac && !a->e[i].ac.resolved) {
            sbx_issue_add(lost, SBX_ERROR, 0, (int)i, -1, TL(lang, sweatbox_air_write_no_place), a->e[i].ac.callsign);
            return -1;
        }
    }
    if (a->title[0] != '\0')
        put_text(out, a->title);
    if (a->briefing != NULL && a->briefing[0] != '\0')
        put_text(out, a->briefing);
    if (out->len > start) {
        if (a->n > 0 && a->e[0].is_ac)
            buf_puts(out, EOL);
        sbx_issue_add(lost, SBX_INFO, 0, -1, -1, TL(lang, sweatbox_air_write_title));
    }
    for (i = 0; i < a->n && !out->err; i++) {
        const sbx_air_entry *e = &a->e[i];
        const sbx_acdef *d = &e->ac;
        if (!e->is_ac) {
            if (!sbxt_blank(e->text)) {
                if (out->len > start)
                    buf_puts(out, EOL);
                put_text(out, e->text);
            }
            l.extra += e->extra != NULL;
            continue;
        }
        if (d->delay_s > 0) {
            buf_puts(out, ";@ delay=");
            buf_put_i64(out, d->delay_s);
            buf_puts(out, EOL);
        }
        for (k = 0; k < d->ncmd; k++) {
            buf_puts(out, ";@ do=");
            buf_puts(out, d->cmd[k]);
            buf_puts(out, EOL);
        }
        l.changed += put_aircraft(d, out);
        if (out->err)
            sbx_issue_add(lost, SBX_ERROR, 0, (int)i, -1, TL(lang, sweatbox_air_write_bad_value), d->callsign);
        if (d->note[0] != '\0') {
            slice s = slice_cstr(d->note);
            buf_puts(out, " ; ");
            for (; s.n > 0; s = slice_drop(s, 1))
                buf_putc(out, s.p[0] == '\n' || s.p[0] == '\r' ? ' ' : s.p[0]);
        }
        buf_puts(out, EOL);
        look_at(d, &l);
    }
    if (l.callsign)
        sbx_issue_add(lost, SBX_WARN, 0, -1, -1, TNL(lang, sweatbox_air_write_short_callsign, l.callsign), l.callsign,
                      l.first_callsign);
    if (l.airport)
        sbx_issue_add(lost, SBX_WARN, 0, -1, -1, TNL(lang, sweatbox_air_write_no_airports, l.airport), l.airport,
                      l.first_airport);
    if (l.below)
        sbx_issue_add(lost, SBX_WARN, 0, -1, -1, TNL(lang, sweatbox_air_write_below_sea, l.below), l.below);
    if (l.no_alt)
        sbx_issue_add(lost, SBX_WARN, 0, -1, -1, TNL(lang, sweatbox_air_write_no_altitude, l.no_alt), l.no_alt);
    if (l.changed)
        sbx_issue_add(lost, SBX_INFO, 0, -1, -1, TNL(lang, sweatbox_air_write_colons, l.changed), l.changed);
    if (l.named)
        sbx_issue_add(lost, SBX_INFO, 0, -1, -1, TNL(lang, sweatbox_air_write_places, l.named), l.named);
    if (l.extra || a->extra != NULL) {
        int extra = l.extra + (a->extra != NULL);
        sbx_issue_add(lost, SBX_INFO, 0, -1, -1, TNL(lang, sweatbox_file_unknown_left_out, extra), extra);
    }
    if (layouts)
        sbx_issue_add(lost, SBX_INFO, 0, -1, -1, TL(lang, sweatbox_air_write_left_airport));
    if (tops)
        sbx_issue_add(lost, SBX_INFO, 0, -1, -1, TL(lang, sweatbox_air_write_left_tops));
    if (out->len - start > SBX_FILE_MAX) {
        sbx_issue_add(lost, SBX_ERROR, 0, -1, -1, TL(lang, sweatbox_air_write_too_large), SBX_FILE_MAX / 1024u);
        out->err = 1;
    }
    if (!out->err)
        return 0;
    if (out->len > start)
        out->len = start;
    return -1;
}
