/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox's window without the window (see sweatbox_view.h). */
#include "sweatbox_view.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/slice.h"
#include "text/adapters.h"

#if defined(__GNUC__)
__attribute__((format(printf, 3, 4)))
#endif
static void put(char *out, size_t cap, const char *fmt, ...)
{
    size_t n = strlen(out);
    va_list ap;
    if (n + 1u >= cap)
        return;
    va_start(ap, fmt);
    (void)text_vsnprintf(out + n, cap - n, fmt, ap);
    va_end(ap);
    for (n = strlen(out); n > 0 && ((unsigned char)out[n - 1u] & 0xC0) == 0x80; n--) { /* a character cut in half? */
    }
    if (n > 0 && (unsigned char)out[n - 1u] >= 0xC0) {
        unsigned char c = (unsigned char)out[n - 1u];
        size_t need = c >= 0xF0 ? 4u : c >= 0xE0 ? 3u : 2u;
        if (strlen(out + n - 1u) < need)
            out[n - 1u] = '\0';
    }
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

static int compare(const char *a, const char *b) /* capitals or not */
{
    while (*a != '\0' && lower(*a) == lower(*b))
        a++, b++;
    return lower((unsigned char)*a) - lower((unsigned char)*b);
}

static int begins(const char *s, const char *with)
{
    while (*with != '\0')
        if (lower(*s++) != lower(*with++))
            return 0;
    return 1;
}

/* ---- where things are ---------------------------------------------------- */

typedef struct {
    const osw_size *s;
    osw_box *out;
    int row, gap, edge; /* the height of a field, between two things, around all */
} place;

static int px(const place *p, int at96) { return (at96 * p->s->dpi + 48) / 96; }

static void set(place *p, int i, int x, int y, int w, int h)
{
    osw_box *b = &p->out[i];
    b->x = x;
    b->y = y;
    b->w = w > 0 ? w : 0;
    b->h = h > 0 ? h : 0;
    b->shown = 1;
}

/* Buttons from the right edge of a row leftwards; returns where the space left of them ends. */
static int from_right(place *p, const int *parts, const int *widths, int n, int right, int y)
{
    while (n-- > 0) {
        int w = px(p, widths[n]);
        set(p, parts[n], right - w, y, w, p->row);
        right -= w + p->gap;
    }
    return right;
}

/* A label, a list to choose from, and buttons for what is chosen. */
static void choice(place *p, int label, int list, const int *parts, const int *widths, int n, int left, int right, int y)
{
    int lw = px(p, 56), end = from_right(p, parts, widths, n, right, y), pad = (p->row - p->s->text_h) / 2;
    set(p, label, left, y + pad, lw, p->s->text_h);
    set(p, list, left + lw, y, end - left - lw, p->row);
}

static int row_height(const osw_size *s) { return s->text_h + (10 * s->dpi + 48) / 96; }

#define LEFT_MIN 330  /* the session's half */
#define RIGHT_MIN 370 /* the files' */
#define LIST_ROWS 4
#define LOG_ROWS 3

void osw_smallest(int dpi, int text_h, int *w, int *h)
{
    osw_size s;
    int row, gap = (6 * dpi + 48) / 96;
    memset(&s, 0, sizeof s);
    s.dpi = dpi;
    s.text_h = text_h;
    row = row_height(&s);
    *w = ((LEFT_MIN + RIGHT_MIN + 3 * 8) * dpi + 48) / 96;
    /* the rows above the list, two of buttons, the line and its hint; the two lists */
    *h = 8 * row + 14 * gap + 2 * text_h + (LIST_ROWS + 1 + LOG_ROWS) * (text_h + gap);
}

void osw_layout(const osw_size *s, osw_box out[OSW_PARTS])
{
    static const int steer[] = {OSW_JOIN, OSW_NEW, OSW_LEAVE, OSW_CLOSE}, steer_w[] = {62, 62, 62, 62};
    static const int files[3][3] = {{OSW_AIRPORT_LOAD, OSW_AIRPORT_UPLOAD, OSW_AIRPORT_MORE},
                                    {OSW_SCENARIO_LOAD, OSW_SCENARIO_UPLOAD, OSW_SCENARIO_MORE},
                                    {OSW_SAVED_LOAD, OSW_SAVED_SAVE, OSW_SAVED_MORE}};
    static const int label[] = {OSW_AIRPORT_LABEL, OSW_SCENARIO_LABEL, OSW_SAVED_LABEL};
    static const int list[] = {OSW_AIRPORT, OSW_SCENARIO, OSW_SAVED};
    static const int file_w[] = {62, 70, 26};
    static const int cancel[] = {OSW_FILE_CANCEL}, cancel_w[] = {62};
    static const int head[] = {OSW_ON_TOP, OSW_SWITCH}, head_w[] = {96, 80};
    static const int send[] = {OSW_SEND}, send_w[] = {62};
    place p;
    int i, x, y, end, mid, right, pad, rest, step;
    memset(out, 0, OSW_PARTS * sizeof out[0]);
    p.s = s;
    p.out = out;
    p.row = row_height(s);
    p.gap = px(&p, 6);
    p.edge = px(&p, 8);
    pad = (p.row - s->text_h) / 2;
    right = s->w - p.edge;
    step = p.row + p.gap;

    y = p.edge;
    end = from_right(&p, head, head_w, 2, right, y);
    set(&p, OSW_STATUS, p.edge, y + pad, end - p.edge, s->text_h);
    y += step;

    /* the session on the left, the files on the right */
    mid = p.edge + (s->w - 3 * p.edge) * LEFT_MIN / (LEFT_MIN + RIGHT_MIN);
    set(&p, OSW_SESSION_LABEL, p.edge, y + pad, px(&p, 56), s->text_h);
    set(&p, OSW_SESSION, p.edge + px(&p, 56), y, mid - p.edge - px(&p, 56), p.row);
    x = p.edge + px(&p, 56);
    for (i = 0; i < 4; i++) {
        int w = px(&p, steer_w[i]);
        set(&p, steer[i], x, y + step, w, p.row);
        x += w + p.gap;
    }
    x = p.edge + px(&p, 56);
    set(&p, OSW_PAUSE, x, y + 2 * step, px(&p, 62), p.row);
    set(&p, OSW_BACK, x + px(&p, 62) + p.gap, y + 2 * step, px(&p, 62), p.row);
    set(&p, OSW_SKIP, x + 2 * (px(&p, 62) + p.gap), y + 2 * step, px(&p, 62), p.row);
    for (i = 0; i < 3; i++)
        choice(&p, label[i], list[i], files[i], file_w, 3, mid + p.edge, right, y + i * step);
    y += 3 * step;
    set(&p, OSW_CLOCK, p.edge, y + pad, (s->file ? mid : right) - p.edge, s->text_h);
    if (s->file == 1) {
        end = from_right(&p, cancel, cancel_w, 1, right, y);
        rest = end - mid - p.edge;
        set(&p, OSW_FILE_TEXT, mid + p.edge, y + pad, rest * 2 / 3 - p.gap, s->text_h);
        set(&p, OSW_FILE_BAR, mid + p.edge + rest * 2 / 3, y + pad, rest - rest * 2 / 3, s->text_h);
    } else if (s->file) {
        set(&p, OSW_FILE_TEXT, mid + p.edge, y + pad, right - mid - p.edge, s->text_h);
    }
    y += step;

    /* From the bottom up: the hint, the line, and what is left in the middle. */
    end = s->h - p.edge - s->text_h;
    set(&p, OSW_HINT, p.edge, end, right - p.edge, s->text_h);
    end -= p.row + p.gap;
    set(&p, OSW_LINE_LABEL, p.edge, end + pad, px(&p, 90), s->text_h);
    x = from_right(&p, send, send_w, 1, right, end);
    set(&p, OSW_LINE, p.edge + px(&p, 90), end, x - p.edge - px(&p, 90), p.row);
    end -= p.gap;

    /* The buttons take two rows at most, whether there are any or not: nothing jumps. */
    rest = end - y - 2 * step - s->text_h - 2 * p.gap;
    i = rest * 6 / 10;
    set(&p, OSW_LIST, p.edge, y, right - p.edge, i);
    y += i + p.gap;
    set(&p, OSW_CHOSEN, p.edge, y, right - p.edge, s->text_h);
    y += s->text_h + p.gap / 2;
    for (i = 0, x = p.edge, mid = 0; i < s->nactions && i < OSW_ACTIONS; i++) {
        int w = s->action_w[i] + px(&p, 18);
        if (x + w > right && x > p.edge) {
            if (++mid == 2)
                break; /* the rest is in the list's menu */
            x = p.edge;
        }
        set(&p, OSW_ACTION + i, x, y + mid * step, w < right - x ? w : right - x, p.row);
        x += w + p.gap;
    }
    y += 2 * step;
    set(&p, OSW_LOG, p.edge, y, right - p.edge, end - y);
}

/* ---- what can be done ---------------------------------------------------- */

void osw_clock(uint32_t s, char *out, size_t cap)
{
    out[0] = '\0';
    if (s >= 3600u)
        put(out, cap, "%u:%02u:%02u", (unsigned)(s / 3600u), (unsigned)(s / 60u % 60u), (unsigned)(s % 60u));
    else
        put(out, cap, "%u:%02u", (unsigned)(s / 60u), (unsigned)(s % 60u));
}

void osw_session_text(const oa_sbx_session *s, char *out, size_t cap)
{
    out[0] = '\0';
    put(out, cap, "%u", (unsigned)s->id);
    put(out, cap, "  %s", s->name[0] ? s->name : T(adapters_sweatbox_no_name));
    if (s->icao[0])
        put(out, cap, ", %s", s->icao);
    if (s->owner[0])
        put(out, cap, ", %s", s->owner);
    put(out, cap, ", ");
    put(out, cap, TN(adapters_sweatbox_aircraft, s->aircraft), (unsigned)s->aircraft);
}

static const char *rating(int r)
{
    static const char *const names[] = {"OBS", "S1", "S2", "S3", "C1", "C2", "C3", "I1", "I2", "I3", "SUP", "ADM"};
    return r >= 1 && r <= 12 ? names[r - 1] : "";
}

static void sentence(const oa_sbx_status *st, char *out, size_t cap)
{
    const char *r = rating(st->min_rating);
    switch (st->state) {
    case OA_SBX_UNSUPPORTED: put(out, cap, "%s", T(adapters_sweatbox_state_none)); return;
    case OA_SBX_OFF:
        put(out, cap, "%s", st->may_admin ? T(adapters_sweatbox_state_off_admin) : T(adapters_sweatbox_state_off));
        return;
    case OA_SBX_FORBIDDEN:
        if (r[0])
            put(out, cap, T(adapters_sweatbox_state_needs_rating), r);
        else
            put(out, cap, "%s", T(adapters_sweatbox_state_not_allowed));
        return;
    case OA_SBX_READY:
        if (r[0] && st->min_rating > 1)
            put(out, cap, T(adapters_sweatbox_state_on_from_rating), r);
        else
            put(out, cap, "%s", T(adapters_sweatbox_state_on));
        return;
    default: put(out, cap, "%s", T(adapters_sweatbox_state_not_connected)); return;
    }
}

static void session_line(const oa_sbx_session *s, char *out, size_t cap)
{
    char t[16];
    osw_clock(s->elapsed_s, t, sizeof t);
    out[0] = '\0';
    if (s->paused)
        put(out, cap, T(adapters_sweatbox_paused), t);
    else
        put(out, cap, "%s", t);
    if (s->icao[0])
        put(out, cap, "  \xc2\xb7  %s", s->icao);
    if (s->freq_khz != 0)
        put(out, cap, "  \xc2\xb7  %u.%03u", (unsigned)(s->freq_khz / 1000u), (unsigned)(s->freq_khz % 1000u));
    put(out, cap, "  \xc2\xb7  ");
    put(out, cap, TN(adapters_sweatbox_aircraft, s->aircraft), (unsigned)s->aircraft);
    if (s->waiting > 0) {
        osw_clock(s->next_s, t, sizeof t);
        put(out, cap, ", ");
        put(out, cap, TN(adapters_sweatbox_to_come, s->waiting), (unsigned)s->waiting, t);
    }
}

void osw_state_of(const oa_sbx_status *st, const oa_sbx_session *cur, uint32_t chosen, osw_state *out)
{
    static const int ready[] = {OSW_SESSION, OSW_NEW,       OSW_LOG,           OSW_LINE,           OSW_SEND,
                                OSW_AIRPORT, OSW_SCENARIO,  OSW_SAVED,         OSW_AIRPORT_UPLOAD, OSW_SCENARIO_UPLOAD,
                                OSW_LIST,    OSW_SAVED_MORE, OSW_AIRPORT_MORE, OSW_SCENARIO_MORE};
    static const int steers[] = {OSW_CLOSE, OSW_PAUSE, OSW_SKIP, OSW_AIRPORT_LOAD, OSW_SCENARIO_LOAD, OSW_SAVED_SAVE};
    size_t i;
    int k;
    memset(out, 0, sizeof *out);
    out->can[OSW_ON_TOP] = 1;
    sentence(st, out->status, sizeof out->status);
    if (st->may_admin && !st->forced && st->state >= OA_SBX_OFF) {
        put(out->button, sizeof out->button, "%s", st->enabled ? T(adapters_sweatbox_state_turn_off) : T(adapters_sweatbox_state_turn_on));
        out->can[OSW_SWITCH] = 1;
    }
    if (st->state != OA_SBX_READY)
        return;
    for (i = 0; i < sizeof ready / sizeof ready[0]; i++)
        out->can[ready[i]] = 1;
    out->can[OSW_NEW] = st->max_sessions == 0 || st->sessions < st->max_sessions;
    out->can[OSW_JOIN] = chosen != 0 && (cur == NULL || cur->id != chosen);
    out->can[OSW_SAVED_LOAD] = 1; /* it opens a session of its own if there is none */
    if (cur == NULL) {
        out->can[OSW_AIRPORT_LOAD] = out->can[OSW_SCENARIO_LOAD] = out->can[OSW_NEW]; /* they open one, too */
        put(out->clock, sizeof out->clock, "%s", T(adapters_sweatbox_load_or_join));
        return;
    }
    out->joined = 1;
    out->steer = cur->mine != 0;
    out->paused = cur->paused != 0;
    session_line(cur, out->clock, sizeof out->clock);
    out->can[OSW_LEAVE] = 1;
    for (i = 0; i < sizeof steers / sizeof steers[0]; i++)
        out->can[steers[i]] = out->steer;
    out->can[OSW_BACK] = out->steer && cur->rewind_s > 0;
    out->can[OSW_SAVED_LOAD] = out->steer;
    for (k = OSW_ACTION; k <= OSW_ACTION_LAST; k++)
        out->can[k] = out->steer;
}

/* ---- the list of aircraft ------------------------------------------------ */

const text_ref osw_col_name[OSW_COLS] = {
    [OSW_C_CALLSIGN] = TR(adapters_sweatbox_column_callsign), [OSW_C_TYPE] = TR(adapters_sweatbox_column_type),
    [OSW_C_STATUS] = TR(adapters_sweatbox_column_status),     [OSW_C_TODO] = TR(adapters_sweatbox_column_instruction),
    [OSW_C_ALT] = TR(adapters_sweatbox_column_altitude),      [OSW_C_SPEED] = TR(adapters_sweatbox_column_speed),
    [OSW_C_PLAN] = TR(adapters_sweatbox_column_from_to)};
const int osw_col_width[OSW_COLS] = {76, 52, 180, 180, 66, 50, 84};

static void row_of(const oa_sbx_aircraft *a, osw_row *r)
{
    memset(r, 0, sizeof *r); /* rows are compared as they are */
    r->id = a->session;
    r->st = a->st;
    put(r->cell[OSW_C_CALLSIGN], OSW_CELL, "%s", a->callsign);
    put(r->cell[OSW_C_TYPE], OSW_CELL, "%s", a->type);
    put(r->cell[OSW_C_STATUS], OSW_CELL, "%s", a->status);
    put(r->cell[OSW_C_TODO], OSW_CELL, "%s", a->todo);
    if (!a->on_ground)
        put(r->cell[OSW_C_ALT], OSW_CELL, "%d%s", (int)a->alt_ft,
            a->vs_fpm > 150 ? " \xe2\x86\x91" : a->vs_fpm < -150 ? " \xe2\x86\x93" : "");
    if (a->gs_kt > 0)
        put(r->cell[OSW_C_SPEED], OSW_CELL, "%d", (int)a->gs_kt);
    if (a->dep[0] || a->arr[0])
        put(r->cell[OSW_C_PLAN], OSW_CELL, "%s \xe2\x80\x93 %s", a->dep, a->arr);
}

static int less(int a, int b) { return (a > b) - (a < b); }

static int order(const oa_sbx_aircraft *a, const oa_sbx_aircraft *b, int col, int down)
{
    int r = 0;
    switch (col) {
    case OSW_C_TYPE: r = compare(a->type, b->type); break;
    case OSW_C_STATUS:
        r = less(a->st, b->st); /* from the stand to the sky and back */
        if (r == 0)
            r = compare(a->status, b->status);
        break;
    case OSW_C_TODO: r = compare(a->todo, b->todo); break;
    case OSW_C_ALT: r = less(a->on_ground ? -99999 : a->alt_ft, b->on_ground ? -99999 : b->alt_ft); break;
    case OSW_C_SPEED: r = less(a->gs_kt, b->gs_kt); break;
    case OSW_C_PLAN:
        r = compare(a->dep, b->dep);
        if (r == 0)
            r = compare(a->arr, b->arr);
        break;
    default: break;
    }
    if (r == 0) /* always one order */
        r = compare(a->callsign, b->callsign);
    if (r == 0)
        r = (a->session > b->session) - (a->session < b->session);
    return down ? -r : r;
}

static int grow(osw_table *t, size_t n)
{
    size_t cap = t->cap ? t->cap : 64u;
    void *a, *o, *r, *c;
    if (n <= t->cap)
        return 0;
    if (n > 10000u)
        return -1;
    while (cap < n)
        cap *= 2u;
    if ((a = realloc(t->raw, cap * sizeof *t->raw)) != NULL)
        t->raw = a;
    if ((o = realloc(t->order, cap * sizeof *t->order)) != NULL)
        t->order = o;
    if ((r = realloc(t->row, cap * sizeof *t->row)) != NULL)
        t->row = r;
    if ((c = realloc(t->changed, cap)) != NULL)
        t->changed = c;
    if (a == NULL || o == NULL || r == NULL || c == NULL)
        return -1;
    t->cap = cap;
    return 0;
}

/* The rows of n aircraft, and which of them are not what they were. */
static void rows(osw_table *t, size_t n)
{
    size_t i, k;
    osw_row r;
    for (i = 0; i < n; i++) {
        for (k = i; k > 0 && order(&t->raw[t->order[k - 1u]], &t->raw[i], t->col, t->down) > 0; k--)
            t->order[k] = t->order[k - 1u];
        t->order[k] = i;
    }
    for (i = 0; i < n; i++) {
        row_of(&t->raw[t->order[i]], &r);
        t->changed[i] = i >= t->n || memcmp(&r, &t->row[i], sizeof r) != 0;
        if (t->changed[i])
            t->row[i] = r;
    }
    t->n = n;
}

int osw_table_set(osw_table *t, const oa_sbx_aircraft *ac, size_t n)
{
    if (grow(t, n) != 0)
        return -1;
    if (n > 0)
        memcpy(t->raw, ac, n * sizeof *ac);
    rows(t, n);
    if (osw_table_find(t, t->chosen) == t->n)
        t->chosen = 0;
    return 0;
}

int osw_table_sort(osw_table *t, int col)
{
    if (col < 0 || col >= OSW_COLS)
        return -1;
    t->down = col == t->col && !t->down;
    t->col = col;
    rows(t, t->n);
    return 0;
}

const oa_sbx_aircraft *osw_table_at(const osw_table *t, size_t row)
{
    return row < t->n ? &t->raw[t->order[row]] : NULL;
}

size_t osw_table_find(const osw_table *t, uint64_t id)
{
    size_t i;
    if (id == 0)
        return t->n;
    for (i = 0; i < t->n && t->row[i].id != id; i++) {
    }
    return i;
}

size_t osw_table_type(const osw_table *t, size_t from, const char *with)
{
    size_t i;
    for (i = 0; i < t->n; i++) {
        size_t k = (from + i) % t->n;
        if (begins(t->row[k].cell[OSW_C_CALLSIGN], with))
            return k;
    }
    return t->n;
}

void osw_table_free(osw_table *t)
{
    free(t->raw);
    free(t->order);
    free(t->row);
    free(t->changed);
    memset(t, 0, sizeof *t);
}

/* ---- files --------------------------------------------------------------- */

static int ends(const char *s, size_t n, const char *with)
{
    size_t k = strlen(with), i;
    if (n < k)
        return 0;
    for (i = 0; i < k; i++)
        if (lower(s[n - k + i]) != with[i])
            return 0;
    return 1;
}

const char *osw_kind_word(int kind)
{
    return kind == OA_SBX_AIRPORT ? "airport" : kind == OA_SBX_SCENARIO ? "scenario" : "saved";
}

int osw_library_name(const char *path, char out[OA_SBX_NAME_MAX + 1u], int *kind)
{
    static const struct { const char *ext; int kind; } known[] = {{".airport.json", OA_SBX_AIRPORT},
                                                                  {".scenario.json", OA_SBX_SCENARIO},
                                                                  {".apt", OA_SBX_AIRPORT},
                                                                  {".air", OA_SBX_SCENARIO},
                                                                  {".json", 0}};
    const char *p = path, *s;
    size_t n, i, k = 0;
    for (s = path; *s != '\0'; s++)
        if (*s == '/' || *s == '\\' || *s == ':')
            p = s + 1;
    n = strlen(p);
    *kind = 0;
    for (i = 0; i < sizeof known / sizeof known[0]; i++)
        if (ends(p, n, known[i].ext)) {
            n -= strlen(known[i].ext);
            *kind = known[i].kind;
            break;
        }
    for (i = 0; i < n && k < OA_SBX_NAME_MAX; i++) {
        char c = p[i];
        int plain = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || strchr("_-()", c) != NULL;
        if (((unsigned char)c & 0xC0) == 0x80)
            continue; /* the rest of a character */
        if (!plain && c != '.')
            c = c == ' ' || c == '\t' ? ' ' : '_';
        if ((c == ' ' || c == '.') && k == 0)
            continue;
        out[k++] = c;
    }
    while (k > 0 && (out[k - 1u] == ' ' || out[k - 1u] == '.'))
        k--;
    out[k] = '\0';
    return k > 0 ? 0 : -1;
}

static const oa_sbx_file *in_library(const char *name, int kind, const oa_sbx_file *f, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (f[i].kind == kind && compare(f[i].name, name) == 0)
            return &f[i];
    return NULL;
}

int osw_free_name(char name[OA_SBX_NAME_MAX + 1u], int kind, const oa_sbx_file *f, size_t n)
{
    const oa_sbx_file *have = in_library(name, kind, f, n);
    char base[OA_SBX_NAME_MAX + 1u];
    int k;
    if (have == NULL || have->mine)
        return have != NULL;
    memcpy(base, name, sizeof base);
    for (k = 2; k < 100; k++) {
        char end[8];
        size_t len, at = strlen(base);
        (void)snprintf(end, sizeof end, " (%d)", k % 100);
        len = strlen(end);
        if (at > OA_SBX_NAME_MAX - len)
            at = OA_SBX_NAME_MAX - len;
        memcpy(name, base, at);
        memcpy(name + at, end, len + 1u);
        have = in_library(name, kind, f, n);
        if (have == NULL || have->mine)
            return have != NULL;
    }
    return 0; /* the server says what it thinks of it */
}

void osw_disk_name(const char *name, int kind, char *out, size_t cap)
{
    const char *ext = kind == OA_SBX_AIRPORT ? ".airport.json" : ".scenario.json";
    out[0] = '\0';
    put(out, cap, "%s", name);
    if (!ends(name, strlen(name), ext))
        put(out, cap, "%s", ext);
}

void osw_file_text(int up, const char *name, const oa_sbx_progress *p, char *out, size_t cap)
{
    out[0] = '\0';
    if (p->state == OA_SBX_P_RUNNING) {
        unsigned done = (unsigned)(p->done / 1024u), all = (unsigned)((p->all + 1023u) / 1024u);
        if (p->all > 0 && p->done < p->all)
            put(out, cap, up ? T(adapters_sweatbox_file_sending_part) : T(adapters_sweatbox_file_fetching_part), name, done, all);
        else if (p->all > 0 && up)
            put(out, cap, T(adapters_sweatbox_file_checked), name);
        else
            put(out, cap, up ? T(adapters_sweatbox_file_sending) : T(adapters_sweatbox_file_fetching), name);
    } else if (p->state == OA_SBX_P_DONE) {
        put(out, cap, up ? T(adapters_sweatbox_file_stored) : T(adapters_sweatbox_file_fetched), name);
    } else {
        put(out, cap, up ? T(adapters_sweatbox_file_not_stored) : T(adapters_sweatbox_file_not_arrived), name);
    }
}

/* ---- the conversation ---------------------------------------------------- */

void osw_line_text(const oa_sbx_line *l, int at, char *out, size_t cap)
{
    const char *cs = l->callsign, *t = l->text;
    out[0] = '\0';
    if (l->kind == OA_SBX_L_OK && t[0] == '\0')
        return;
    put(out, cap, "%02d:%02d  ", at / 3600 % 24, at / 60 % 60);
    switch (l->kind) {
    case OA_SBX_L_SENT: put(out, cap, cs[0] ? "> %s, %s" : "> %s%s", cs, t); break;
    case OA_SBX_L_ERROR:
        put(out, cap, "    ");
        put(out, cap, T(adapters_sweatbox_error), t);
        break;
    case OA_SBX_L_TEXT:
    case OA_SBX_L_OK: put(out, cap, "    %s", t); break;
    default: put(out, cap, cs[0] ? "%s: %s" : "%s%s", cs, t); break;
    }
}

static char *copy(const char *s)
{
    size_t n = strlen(s) + 1u;
    char *p = malloc(n);
    if (p != NULL)
        memcpy(p, s, n);
    return p;
}

void osw_history_add(osw_history *h, const char *line)
{
    char *p;
    free(h->draft);
    h->draft = NULL;
    if (line[0] != '\0' && (h->n == 0 || strcmp(h->line[h->n - 1u], line) != 0) && (p = copy(line)) != NULL) {
        if (h->n == OSW_HISTORY) {
            free(h->line[0]);
            memmove(&h->line[0], &h->line[1], (OSW_HISTORY - 1u) * sizeof h->line[0]);
            h->n--;
        }
        h->line[h->n++] = p;
    }
    h->at = h->n;
}

const char *osw_history_step(osw_history *h, int step, const char *now)
{
    if (step < 0) {
        if (h->at == 0)
            return NULL;
        if (h->at == h->n) {
            free(h->draft);
            h->draft = copy(now);
        }
        return h->line[--h->at];
    }
    if (h->at == h->n)
        return NULL;
    if (++h->at < h->n)
        return h->line[h->at];
    return h->draft != NULL ? h->draft : "";
}

void osw_history_free(osw_history *h)
{
    while (h->n > 0)
        free(h->line[--h->n]);
    free(h->draft);
    memset(h, 0, sizeof *h);
}

/* The next word of *p, and *p after it. */
static size_t word(const char **p, const char **w)
{
    size_t n;
    *p += strspn(*p, " ");
    *w = *p;
    n = strcspn(*p, " ;");
    *p += n;
    return n;
}

static int is_word(const char *all, const char *w, size_t n)
{
    while (*all != '\0') {
        size_t k = strcspn(all, " "), i;
        for (i = 0; k == n && i < n && lower(all[i]) == lower(w[i]); i++) {
        }
        if (k == n && i == n)
            return 1;
        all += k + (all[k] == ' ');
    }
    return 0;
}

/* "on course", "resume own navigation", "cleared as filed": what is said in several words, by the first two. The server decides
 * what it is; here only whether the aircraft that is chosen goes with it. */
static int said(const char *w, size_t k, const char *p)
{
    static const char *const two[][2] = {{"on", "course"}, {"continue", "on"}, {"as", "filed"}, {"cleared", "as"},
                                         {"flight", "planned"}, {"resume", "own nav navigation flight flightplan"}};
    const char *next;
    size_t m = word(&p, &next), i;
    for (i = 0; i < sizeof two / sizeof two[0]; i++)
        if (is_word(two[i][0], w, k))
            return m > 0 && is_word(two[i][1], next, m);
    return 0;
}

int osw_for_aircraft(const oa_sbx_command *c, size_t n, const char *line)
{
    const char *p = line, *w;
    size_t k = word(&p, &w), i;
    if (k == 0 || memchr(w, ',', k) != NULL)
        return 0;
    if (is_word("in", w, k)) { /* in 30 cto */
        (void)word(&p, &w);
        k = word(&p, &w);
    }
    if (said(w, k, p))
        return 1;
    for (i = 0; i < n; i++)
        if (is_word(c[i].name, w, k) || is_word(c[i].aliases, w, k))
            return (c[i].flags & OA_SBX_C_AIRCRAFT) != 0;
    return 0;
}

int osw_complete(const char *line, size_t cursor, const oa_sbx_completion *c, char *out, size_t cap, size_t *at)
{
    size_t n = strlen(line), k = strlen(c->text), from = c->at;
    if (cursor > n || from > cursor || from + k + (n - cursor) + 1u > cap)
        return -1;
    memcpy(out, line, from);
    memcpy(out + from, c->text, k);
    memcpy(out + from + k, line + cursor, n - cursor + 1u);
    *at = from + k;
    return 0;
}

/* ---- its place ----------------------------------------------------------- */

#define PLACE_NUMBERS (9 + OSW_COLS)

void osw_place_default(osw_place *p)
{
    memset(p, 0, sizeof *p);
    p->dpi = 96;
    memcpy(p->width, osw_col_width, sizeof p->width);
}

static int between(int v, int lo, int hi) { return v >= lo && v <= hi; }

int osw_place_read(const char *text, size_t n, osw_place *p)
{
    slice rest = slice_make(text, n);
    int v[PLACE_NUMBERS];
    size_t i, k;
    osw_place_default(p);
    if (rest.n < 3u || memcmp(rest.p, "v1 ", 3) != 0)
        return -1;
    rest = slice_drop(rest, 3);
    for (i = 0; i < PLACE_NUMBERS; i++) {
        for (k = 0; k < rest.n && rest.p[k] != ' ' && rest.p[k] != '\n' && rest.p[k] != '\r'; k++) {
        }
        if (slice_to_int(slice_make(rest.p, k), -100000, 100000, &v[i]) != 0)
            return -1;
        rest = slice_drop(rest, k < rest.n ? k + 1u : k);
    }
    if (!between(v[2], 100, 20000) || !between(v[3], 100, 20000) || !between(v[4], 96, 960) || !between(v[7], 0, OSW_COLS - 1))
        return -1;
    for (i = 0; i < OSW_COLS; i++)
        if (!between(v[9u + i], 0, 2000))
            return -1;
    p->x = v[0];
    p->y = v[1];
    p->w = v[2];
    p->h = v[3];
    p->dpi = v[4];
    p->maximized = v[5] != 0;
    p->on_top = v[6] != 0;
    p->col = v[7];
    p->down = v[8] != 0;
    memcpy(p->width, &v[9], sizeof p->width);
    return 0;
}

int osw_place_write(const osw_place *p, char *out, size_t cap)
{
    int i;
    out[0] = '\0';
    put(out, cap, "v1 %d %d %d %d %d %d %d %d %d", p->x, p->y, p->w, p->h, p->dpi, p->maximized, p->on_top, p->col, p->down);
    for (i = 0; i < OSW_COLS; i++)
        put(out, cap, " %d", p->width[i]);
    put(out, cap, "\n");
    return (int)strlen(out);
}

void osw_place_fit(osw_place *p, int left, int top, int right, int bottom)
{
    if (p->w > right - left)
        p->w = right - left;
    if (p->h > bottom - top)
        p->h = bottom - top;
    if (p->x + p->w > right)
        p->x = right - p->w;
    if (p->y + p->h > bottom)
        p->y = bottom - p->h;
    if (p->x < left)
        p->x = left;
    if (p->y < top)
        p->y = top;
}
