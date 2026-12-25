/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Scenario tab of the sweatbox window (sbxwin.h): the aircraft of a
 * training session, on the map of their airport (ui_sbxairmap.c), as a table
 * and on a time line (ui_sbxairtab.c), and in the panel at the right: all about
 * the one chosen (or all chosen), many made at once, the file as a whole, and
 * what is wrong. What is done to the scenario is in airedit.h, its file in
 * eddoc.h; this is only the screen. */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "gui/input.h"
#include "gui/sbxeds.h"
#include "gui/ui_sbxair.h"
#include "sweatbox/cmd.h"
#include "sweatbox/native.h"
#include "sweatbox/sim.h"
#include "sweatbox/types.h"

#define BAR 40.0f
#define GRAB_H 7.0f
#define CHECK_S 0.2

/* ---- small things ------------------------------------------------------------------------- */

void air_words(char *out, size_t cap, const char *a, const char *b, const char *c)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, a);
    gm_str_puts(&s, b);
    gm_str_puts(&s, c);
}

static void count_words(char *out, size_t cap, long n, const char *one, const char *many)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_u64(&s, (uint64_t)(n < 0 ? 0 : n));
    gm_str_puts(&s, n == 1 ? one : many);
}

static void number(char *out, size_t cap, double v, int decimals)
{
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_fixed(&s, v, decimals);
}

/* 4 as "4", 4.5 as "4.5". */
static void miles(char *out, size_t cap, double v) { number(out, cap, v, fabs(v - floor(v + 0.5)) < 0.05 ? 0 : 1); }

unsigned air_id(const airtab *t, size_t row) { return row < t->e.nview ? t->e.id[t->e.view[row]] : 0u; }
int air_shift(const airtab *t) { return t->k.ctx->input.keyboard.keys[NK_KEY_SHIFT].down != 0; }
void air_refuse(airtab *t, struct nk_rect at, const char *why) { edk_say_at(&t->k, at, why); }

size_t air_chosen(const airtab *t)
{
    size_t i, n = 0;
    if (t->e.nmark == 0)
        return !t->at_new && aed_current(&t->e) != NULL;
    for (i = 0; i < t->e.nview; i++)
        n += aed_marked(&t->e, i) && aed_aircraft(&t->e, i) != NULL;
    return n;
}

void air_go(airtab *t, size_t row, int col, int extend)
{
    t->at_new = 0;
    aed_go(&t->e, row, col, extend);
    t->reveal = 2;
}

void air_type_words(const char *type, char *out, size_t cap)
{
    const sbx_type *y = sbx_type_find(type);
    gm_str s;
    gm_str_init(&s, out, cap);
    if (y == NULL)
        return;
    gm_str_puts(&s, y->engine == 'J' ? "jet" : y->engine == 'T' ? "turboprop" : y->engine == 'H' ? "helicopter" : "piston");
    gm_str_puts(&s, y->weight == 'H' ? ", heavy" : y->weight == 'L' ? ", large" : ", small");
    if (y->engine != 'H') {
        gm_str_puts(&s, ", size ");
        gm_str_putc(&s, sbx_type_size(y));
    }
}

/* ---- the document --------------------------------------------------------------------------- */

static int write_air(airtab *t, buf *out, int with_airport)
{
    sbx_air a;
    int rc;
    if (aed_document(&t->e, &a) != 0)
        return -1;
    if (a.airport[0] == '\0' && t->e.apt != NULL) /* so that the next one who opens it finds it */
        memcpy(a.airport, t->e.apt->icao, sizeof a.airport);
    if (with_airport && a.own_airport == NULL && t->e.apt != NULL && (a.own_airport = malloc(sizeof *a.own_airport)) != NULL &&
        sbx_apt_copy(a.own_airport, t->e.apt) != 0) {
        free(a.own_airport);
        a.own_airport = NULL;
    }
    rc = sbx_scenario_write(&a, out);
    sbx_air_free(&a);
    return rc;
}

static int doc_write(void *ud, buf *out) { return write_air(ud, out, 0); }

/* For the session: a server that does not have the airport gets it along. */
static int doc_send(void *ud, buf *out)
{
    airtab *t = ud;
    const sbxc_view *v = sbxc_get(sbw_box(t->w));
    size_t i, had = out->len;
    int need = t->e.apt != NULL;
    for (i = 0; i < v->nfiles && need; i++)
        need = v->files[i].kind != V2_SBX_F_AIRPORT || strcmp(v->files[i].icao, t->e.apt->icao) != 0;
    if (write_air(t, out, need) == 0)
        return 0;
    out->len = had; /* too large with it */
    out->err = 0;
    return write_air(t, out, 0);
}

static int doc_old(void *ud, buf *out, sbx_issues *lost)
{
    airtab *t = ud;
    sbx_air a;
    int rc;
    if (aed_document(&t->e, &a) != 0)
        return -1;
    if (t->e.apt != NULL)
        (void)sbx_air_resolve(&a, t->e.apt, NULL);
    rc = sbx_air_write(&a, out, lost);
    sbx_air_free(&a);
    return rc;
}

static void begin_with(airtab *t)
{
    t->at_new = t->e.nview == 0;
    t->panel = AIR_ONE;
    t->low = AIR_TABLE;
    t->back_col = -1;
    t->tx = t->ty = t->ly = 0.0f;
    t->g_ready = t->have_made = 0;
    t->marked = 0;
    t->looked_for = 0;
    t->want = 0;
    t->chip = 0;
    t->reveal = 1;
    t->seen = t->can_of = 0;
    memset(t->height, 0, sizeof t->height);
}

/* Before another document: without its airport. */
static void no_source(airtab *t)
{
    (void)aed_set_airport(&t->e, NULL);
    t->src = AIR_NOWHERE;
    t->src_path[0] = t->src_name[0] = '\0';
}

static int doc_load(void *ud, slice text, const char *path, int saved, sbx_issues *bad, char *why, size_t cap)
{
    airtab *t = ud;
    sbx_air a;
    sbx_format fmt = SBX_FMT_UNKNOWN;
    if (sbx_scenario_read(text, &a, bad, &fmt) != 0) {
        gw_copy(why, cap, bad->n > 0 ? bad->v[bad->n - 1u].text : "this is not a scenario.");
        return -1;
    }
    no_source(t);
    aed_reset(&t->e, &a, saved);
    if (t->e.apt != NULL)
        t->src = AIR_OWN;
    gw_copy(t->src_path, sizeof t->src_path, path); /* its airport may be beside it */
    begin_with(t);
    t->started = 1;
    t->fit = 1;
    t->offer = fmt == SBX_FMT_AIR;
    return 0;
}

static void doc_fresh(void *ud)
{
    airtab *t = ud;
    sbx_air a;
    no_source(t);
    sbx_air_init(&a);
    aed_reset(&t->e, &a, 1);
    begin_with(t);
    t->started = t->offer = 0;
}

static int doc_dirty(void *ud) { return aed_dirty(&((airtab *)ud)->e); }
static unsigned long doc_rev(void *ud)
{
    const aed *e = &((airtab *)ud)->e;
    return e->rev * 8191ul + (e->head.embed ? e->apt_gen : 0ul);
}
static void doc_saved(void *ud) { aed_mark_saved(&((airtab *)ud)->e); }
static int doc_changes(void *ud) { return aed_changes(&((airtab *)ud)->e); }
static const char *doc_label(void *ud, int redo) { return redo ? aed_redo_label(&((airtab *)ud)->e) : aed_undo_label(&((airtab *)ud)->e); }

static void doc_undo(void *ud, int redo)
{
    airtab *t = ud;
    if ((redo ? aed_redo(&t->e) : aed_undo(&t->e)) == 0) {
        t->reveal = 2;
        if (t->e.nview > 0 && (t->e.nmark > 0 || t->e.cur < t->e.nview))
            t->at_new = 0;
    }
}

static void doc_suggest(void *ud, char *out, size_t cap)
{
    const airtab *t = ud;
    const char *code = t->e.head.airport[0] ? t->e.head.airport : t->e.apt != NULL ? t->e.apt->icao : "", *z = t->e.head.title;
    size_t n, i;
    gm_str s;
    gm_str_init(&s, out, cap);
    gm_str_puts(&s, code);
    n = strlen(code);
    if (z[0] && strncmp(z, code, n) == 0) /* "EIDW evening" in EIDW */
        z += n;
    if (z[0] && n > 0 && z[0] != ' ')
        gm_str_putc(&s, ' ');
    for (i = 0; z[i] && i < 60u; i++) /* only what is good in a name everywhere */
        if ((unsigned char)z[i] >= 0x80 || (z[i] >= '0' && z[i] <= '9') || (z[i] >= 'A' && z[i] <= 'Z') || (z[i] >= 'a' && z[i] <= 'z') ||
            strchr(" -_()", z[i]) != NULL)
            gm_str_putc(&s, z[i]);
    n = strlen(out);
    while (n > 0 && out[n - 1u] == ' ')
        out[--n] = '\0';
}

/* The fields that are of the scenario, and not of the window. */
static int ours(int id)
{
    return id == AF_CELL || id == AF_TITLE || id == AF_AIRPORT || id == AF_BRIEF || id == AF_HEADING_TEXT || (id >= AF_ONE && id < AF_CMD_END);
}

/* Entries by their place in the file, for the copy for a crash: 0 none, else 1 + entry * 32 + the rest. */
static unsigned long about_out(void *ud, int id, unsigned long about)
{
    const aed *e = &((airtab *)ud)->e;
    unsigned long per = id == AF_CELL ? 32ul : 2ul;
    unsigned long of = id == AF_CELL ? (about - 1ul) / per : about / per, rest = id == AF_CELL ? (about - 1ul) % per : 0ul;
    size_t i;
    if (about == 0)
        return 0;
    for (i = 0; i < e->d.n; i++)
        if (e->id[i] == of)
            return 1ul + (unsigned long)(i + 1u) * 32ul + rest;
    return 1ul + rest; /* the empty row */
}

static unsigned long about_in(void *ud, int id, unsigned long kept)
{
    const aed *e = &((airtab *)ud)->e;
    unsigned long i = (kept - 1ul) / 32ul, rest = (kept - 1ul) % 32ul, of;
    if (i > e->d.n)
        return 0;
    of = i > 0 ? e->id[i - 1u] : 0ul;
    return id == AF_CELL ? of * 32ul + rest + 1ul : of * 2ul;
}

static const edd_ops OPS = {"scenario", "A scenario", V2_SBX_F_SCENARIO, "Scenarios", SBW_EXT_SCENARIO, SBX_SCENARIO_EXT, ".air",
                            doc_write, doc_old, doc_load, doc_fresh, doc_dirty, doc_rev, doc_saved, doc_changes, doc_label, doc_undo,
                            doc_suggest, doc_send, ours, about_out, about_in,
                            "Shorten routes and remarks, take the airport out of it, or make two of it."};

/* ---- fields ----------------------------------------------------------------------------------- */

static int numeric(const char *text, double lo, double hi, double *v, const char *say, char *why, size_t cap)
{
    size_t n;
    while (*text == ' ')
        text++;
    for (n = strlen(text); n > 0 && text[n - 1u] == ' '; n--)
        ;
    if (slice_to_double(slice_make(text, n), v) == 0 && *v >= lo && *v <= hi)
        return 0;
    gw_copy(why, cap, say);
    return -1;
}

/* The row the panel is about: the cursor's, or with that on a heading the first aircraft chosen. */
static size_t subject(const airtab *t)
{
    size_t i;
    if (t->at_new || aed_current(&t->e) != NULL)
        return t->e.cur;
    for (i = 0; t->e.nmark > 0 && i < t->e.nview; i++)
        if (aed_marked(&t->e, i) && aed_aircraft(&t->e, i) != NULL)
            return i;
    return t->e.cur;
}

static const sbx_acdef *shown(const airtab *t) { return t->at_new ? NULL : aed_aircraft(&t->e, subject(t)); }

/* What a field of the panel is about: the row, and whether it is for all that are chosen. */
static unsigned long about(const airtab *t) { return (unsigned long)air_id(t, subject(t)) * 2ul + (air_chosen(t) > 1u ? 1ul : 0ul); }

/* The rows a panel's text was typed for are chosen (they may not be any more). */
static int still(airtab *t, unsigned long of)
{
    size_t row = aed_find_id(&t->e, (unsigned)(of / 2ul));
    if (row >= t->e.nview)
        return -1;
    if (about(t) != of) {
        aed_go(&t->e, row, -1, 0);
        t->at_new = 0;
    }
    return 0;
}

static int gen_field(airtab *t, aed_gen *g, int id, const char *text, char *why, size_t cap)
{
    double v = 0.0;
    int s = 0;
#define GF_NUM(lo, hi, say, set)                             \
    do {                                                  \
        if (numeric(text, (lo), (hi), &v, (say), why, cap) != 0) \
            return -1;                                    \
        set;                                              \
    } while (0)
#define GF_TIME(set)                                                                     \
    do {                                                                              \
        if (aed_parse_time(text[0] ? text : "0", &s) != 0) {                          \
            gw_copy(why, cap, "A time, as in 90, 1:30 or 2 min.");                    \
            return -1;                                                                \
        }                                                                             \
        set;                                                                          \
    } while (0)
#define GF_TEXT(f)                                                        \
    do {                                                               \
        if (strlen(text) >= sizeof g->f) {                             \
            gw_copy(why, cap, "That is too long.");                    \
            return -1;                                                 \
        }                                                              \
        gw_copy(g->f, sizeof g->f, text);                              \
        gw_upper(g->f);                                                \
    } while (0)
    switch (id) {
    case AG_COUNT: GF_NUM(1, 100, "From 1 to 100 aircraft.", g->count = (int)v); break;
    case AG_AIRLINES: GF_TEXT(airlines); break;
    case AG_TYPES: GF_TEXT(types); break;
    case AG_PLACES: GF_TEXT(places); break;
    case AG_JETS: GF_NUM(0, 99, "From 0 to 99 parts.", g->jets = (int)v); break;
    case AG_TURBOPROPS: GF_NUM(0, 99, "From 0 to 99 parts.", g->turboprops = (int)v); break;
    case AG_PROPS: GF_NUM(0, 99, "From 0 to 99 parts.", g->props = (int)v); break;
    case AG_FIRST_S: GF_TIME(g->first_s = s); break;
    case AG_EVERY_S: GF_TIME(g->every_s = s); break;
    case AG_FIRST_NM: GF_NUM(1, 60, "From 1 to 60 nm.", g->first_nm = v); break;
    case AG_EVERY_NM: GF_NUM(1, 30, "From 1 to 30 nm.", g->every_nm = v); break;
    case AG_SQUAWK:
        if (text[0] == '\0') {
            g->squawk = 0;
            break;
        }
        if (strlen(text) != 4 || strspn(text, "01234567") != 4) {
            gw_copy(why, cap, "Four digits from 0 to 7. The next aircraft get the next codes.");
            return -1;
        }
        g->squawk = (text[0] - '0') * 1000 + (text[1] - '0') * 100 + (text[2] - '0') * 10 + (text[3] - '0');
        break;
    case AG_HEADING:
        if (strlen(text) >= sizeof t->g_heading) {
            gw_copy(why, cap, "That is too long.");
            return -1;
        }
        gw_copy(t->g_heading, sizeof t->g_heading, text);
        break;
    default: return 0;
    }
#undef GF_NUM
#undef GF_TIME
#undef GF_TEXT
    return 0;
}

static int place_field(airtab *t, int id, const char *text, int commit, char *why, size_t cap)
{
    aed *e = &t->e;
    const sbx_acdef *d = shown(t);
    double v = 0.0;
    int s = 0, rc = 0, dflt = text[strspn(text, " ")] == '\0';
    if (d == NULL)
        return 0;
    switch (id) {
    case AF_NM:
        if (numeric(text, 0.1, 100, &v, "From 0.1 to 100 nautical miles.", why, cap) != 0)
            return -1;
        if (commit)
            rc = d->at == SBX_AT_RADIAL ? aed_place_radial(e, d->at_bearing, v, d->alt_ft, why, cap) : aed_place_final(e, d->at_name, v, t->every_nm, why, cap);
        break;
    case AF_EVERY_NM:
        if (numeric(text, 0, 50, &v, "From 0 to 50 nautical miles.", why, cap) != 0)
            return -1;
        if (commit) {
            t->every_nm = v;
            rc = aed_place_final(e, d->at_name, d->at_nm, v, why, cap);
        }
        break;
    case AF_BEARING:
        if (numeric(text, 0, 360, &v, "A magnetic bearing, from 0 to 360.", why, cap) != 0)
            return -1;
        if (commit)
            rc = aed_place_radial(e, v, d->at_nm, d->alt_ft, why, cap);
        break;
    case AF_ALT:
        if (dflt && (d->at == SBX_AT_FINAL || d->at == SBX_AT_RADIAL))
            v = -1.0;
        else if (numeric(text, -1000, 60000, &v, "Feet above sea level, up to 60000.", why, cap) != 0)
            return -1;
        if (commit)
            (void)aed_set_alt(e, v);
        break;
    case AF_SPEED:
        if (dflt && (d->at == SBX_AT_FINAL || d->at == SBX_AT_RADIAL))
            v = -1.0;
        else if (numeric(text, 0, 600, &v, "Knots, up to 600.", why, cap) != 0)
            return -1;
        if (commit)
            (void)aed_set_speed(e, v);
        break;
    case AF_HDG:
        if (numeric(text, 0, 360, &v, "A magnetic heading, from 0 to 360.", why, cap) != 0)
            return -1;
        if (commit)
            (void)aed_set_heading(e, v);
        break;
    case AF_POS: {
        sbx_acdef x;
        if (sbx_acdef_copy(&x, d) != 0)
            return 0;
        rc = aed_parse_place(e, text, &x, why, cap);
        if (rc == 0 && x.at != SBX_AT_POSITION) {
            gw_copy(why, cap, "Latitude and longitude, as in 53.42 -6.27.");
            rc = -1;
        }
        if (rc == 0 && commit)
            (void)aed_place_at(e, x.pos);
        sbx_acdef_free(&x);
        break;
    }
    default: /* AF_FIRST_S, AF_EVERY_S */
        if (aed_parse_time(dflt ? "0" : text, &s) != 0) {
            gw_copy(why, cap, "A time after the start, as in 90, 1:30 or 2 min.");
            return -1;
        }
        if (commit) {
            if (id == AF_FIRST_S)
                rc = aed_spread(e, s, t->every_s) < 0 ? -1 : 0;
            else {
                t->every_s = s;
                rc = aed_spread(e, d->delay_s, s) < 0 ? -1 : 0;
            }
        }
        break;
    }
    if (commit)
        aed_seal(e);
    return rc;
}

static int apply(void *ud, int id, unsigned long of, const char *text, int commit, char *why, size_t cap)
{
    airtab *t = ud;
    aed *e = &t->e;
    int rc = 0;
    if (id == AF_CELL)
        return air_cell_apply(t, of, text, commit, why, cap);
    if (id == AF_FIND) {
        if (commit)
            gw_copy(t->find, sizeof t->find, text);
        return 0;
    }
    if (id == AF_SERVER)
        return edd_server_name(&t->d, text, commit, why, cap);
    if (id == AF_NEW_CODE) {
        size_t n = strlen(text);
        if (n > 4u || strspn(text, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789") != n) {
            gw_copy(why, cap, "Four letters or digits, as in EIDW.");
            return -1;
        }
        if (commit) {
            gw_copy(t->new_code, sizeof t->new_code, text);
            gw_upper(t->new_code);
        }
        return 0;
    }
    if (id == AF_TITLE || id == AF_AIRPORT || id == AF_BRIEF) {
        if (!commit)
            return 0;
        rc = aed_set_head(e, id == AF_TITLE ? AED_F_TITLE : id == AF_AIRPORT ? AED_F_AIRPORT : AED_F_BRIEFING, text, why, cap);
        aed_seal(e);
        return rc;
    }
    if (id >= AF_GEN && id <= AG_HEADING) {
        aed_gen g = t->g;
        char head[sizeof t->g_heading];
        memcpy(head, t->g_heading, sizeof head);
        rc = gen_field(t, &g, id, text, why, cap);
        if (commit && rc == 0)
            t->g = g;
        else
            memcpy(t->g_heading, head, sizeof head);
        return rc;
    }
    if (id == AF_HEADING_TEXT) {
        size_t row = aed_find_id(e, (unsigned)(of / 2ul));
        return row >= e->nview ? 0 : commit ? aed_set(e, row, AED_C_CALLSIGN, text, why, cap) : aed_test(e, row, AED_C_CALLSIGN, text, why, cap);
    }
    /* the rest is about an aircraft, or all that are chosen */
    if (commit && still(t, of) != 0)
        return 0;
    if (id >= AF_CMD && id < AF_CMD_END) {
        if (!commit)
            return 0;
        aed_seal(e);
        return aed_set_command(e, subject(t), (size_t)(id - AF_CMD), text, why, cap);
    }
    if (id >= AF_ONE && id < AF_ONE + AED_COLS) {
        aed_col c = (aed_col)(id - AF_ONE);
        if (!commit)
            return aed_test(e, aed_find_id(e, (unsigned)(of / 2ul)), c, text, why, cap);
        aed_seal(e);
        return aed_set_marked(e, c, text, why, cap) < 0 ? -1 : 0;
    }
    return place_field(t, id, text, commit, why, cap);
}

/* ---- suggestions -------------------------------------------------------------------------------- */

static int begins(const char *z, const char *with)
{
    for (; *with; z++, with++) {
        char a = *z, b = *with;
        a = a >= 'a' && a <= 'z' ? (char)(a - 32) : a;
        b = b >= 'a' && b <= 'z' ? (char)(b - 32) : b;
        if (a != b)
            return 0;
    }
    return 1;
}

#define SUGGEST 60

/* The commands an aircraft can get, for the last one of the line. */
static void suggest_commands(airtab *t, const char *now)
{
    edk_item it[SUGGEST];
    static char full[SUGGEST][200];
    size_t i, k, n = 0, pre;
    const char *last = strrchr(now, ';'), *w;
    char word[24];
    last = last != NULL ? last + 1 : now;
    while (*last == ' ')
        last++;
    pre = (size_t)(last - now);
    memset(it, 0, sizeof it);
    w = strchr(last, ' ');
    if (w != NULL || pre >= 150u) { /* the command is there: how it goes on */
        const sbx_cmd *c = sbx_cmd_find(last, w != NULL ? (size_t)(w - last) : strlen(last));
        if (c != NULL && c->params[0] && strlen(now) < sizeof full[0]) {
            gw_copy(full[0], sizeof full[0], now);
            it[0].text = full[0];
            it[0].note = c->params;
            it[0].id = 1;
            it[0].flags = EDK_OFF;
            edk_offer(&t->k, it, 1);
        }
        return;
    }
    gw_copy(word, sizeof word, last);
    for (i = 0; i < sbx_cmd_count() && n < SUGGEST; i++) {
        const sbx_cmd *c = sbx_cmd_at(i);
        gm_str s;
        if (!(c->flags & SBX_C_AIRCRAFT) || (c->flags & (SBX_C_DESK | SBX_C_HIDDEN)) || !begins(c->name, word))
            continue;
        gm_str_init(&s, full[n], sizeof full[n]);
        for (k = 0; k < pre; k++)
            gm_str_putc(&s, now[k]);
        gm_str_puts(&s, c->name);
        gm_str_puts(&s, c->params[0] ? " " : "");
        it[n].text = full[n];
        it[n].note = c->help;
        it[n].id = (int)n + 1;
        it[n].flags = c->params[0] ? EDK_MORE : 0;
        n++;
    }
    edk_offer(&t->k, it, n);
}

/* Stands in the order people count, the free ones first. */
typedef struct {
    const char *name, *who;
    char fits;
} stand;

static int by_stand(const void *a, const void *b)
{
    const stand *x = a, *y = b;
    if ((x->who != NULL) != (y->who != NULL))
        return x->who != NULL ? 1 : -1;
    return aed_natural(x->name, y->name);
}

/* All stands, in order; who is on them. The caller frees *out. */
static size_t stands(const airtab *t, stand **out)
{
    const sbx_apt *a = t->e.apt;
    stand *v = a != NULL ? malloc((a->ns + 1u) * sizeof *v) : NULL;
    size_t i, n = 0;
    *out = v;
    if (v == NULL)
        return 0;
    for (i = 0; i < a->ns; i++) {
        long who;
        if (a->s[i].kind != SBX_PARKING)
            continue;
        who = aed_on_stand(&t->e, a->s[i].name, t->at_new ? -1 : (long)t->e.cur);
        v[n].name = a->s[i].name;
        v[n].who = who >= 0 ? aed_aircraft(&t->e, (size_t)who)->callsign : NULL;
        v[n++].fits = a->s[i].size;
    }
    qsort(v, n, sizeof *v, by_stand);
    return n;
}

static void suggest_places(airtab *t, const char *now)
{
    edk_item it[SUGGEST];
    static char note[SUGGEST][40], fin[8][24];
    stand *v;
    size_t n = 0, k, i, nf = 0;
    const sbx_apt *a = t->e.apt;
    int end;
    memset(it, 0, sizeof it);
    for (i = 0; a != NULL && i < a->ns; i++)
        for (end = 0; end < 2 && nf < 8u; end++) {
            if (a->s[i].kind != SBX_RUNWAY)
                continue;
            air_words(fin[nf], sizeof fin[nf], "final ", end ? a->s[i].name2 : a->s[i].name, " ");
            if ((now[0] == '\0' || begins(fin[nf], now) || begins(fin[nf] + 6, now)) && strlen(now) < strlen(fin[nf])) {
                it[n].text = fin[nf];
                it[n].note = "then how many miles out";
                it[n].flags = EDK_MORE;
                it[n].id = (int)n + 1;
                n++;
            }
            nf++;
        }
    if (begins("radial ", now)) {
        it[n].text = "radial ";
        it[n].note = "then bearing, miles, altitude";
        it[n].flags = EDK_MORE;
        it[n].id = (int)n + 1;
        n++;
    }
    k = stands(t, &v);
    for (i = 0; i < k && n < SUGGEST; i++) {
        if (!begins(v[i].name, now))
            continue;
        air_words(note[n], sizeof note[n], v[i].who != NULL ? "taken by " : "free", v[i].who != NULL ? v[i].who : "", "");
        it[n].text = v[i].name;
        it[n].note = note[n];
        it[n].id = (int)n + 1;
        n++;
    }
    edk_offer(&t->k, it, n);
    free(v);
}

void air_suggest(airtab *t, aed_col c, const char *now)
{
    edk_item it[SUGGEST];
    static char note[SUGGEST][40];
    size_t i, n = 0;
    static const struct {
        const char *z, *note;
    } R[] = {{"IFR", "with a clearance"}, {"VFR", "by sight"}, {"SVFR", "special VFR"}, {"DVFR", "defense VFR"}},
      X[] = {{"normal", "it answers with altitude"}, {"standby", "it does not answer"}}, M[] = {{"jet", ""}, {"turboprop", ""}, {"piston", ""}, {"helicopter", ""}};
    memset(it, 0, sizeof it);
    switch (c) {
    case AED_C_TYPE: {
        int pass;
        for (pass = 0; pass < 2; pass++) /* those one meets every day first */
            for (i = 0; i < sbx_type_count() && n < SUGGEST; i++) {
                const sbx_type *y = sbx_type_at(i);
                if ((y->common != 0) != (pass == 0) || !begins(y->icao, now))
                    continue;
                air_type_words(y->icao, note[n], sizeof note[n]);
                it[n].text = y->icao;
                it[n].note = note[n];
                it[n].id = (int)n + 1;
                n++;
            }
        break;
    }
    case AED_C_PLACE: suggest_places(t, now); return;
    case AED_C_DO: suggest_commands(t, now); return;
#define FROM(v)                                                       \
    for (i = 0; i < sizeof(v) / sizeof(v)[0]; i++)                    \
        if (begins((v)[i].z, now)) {                                  \
            it[n].text = (v)[i].z;                                    \
            it[n].note = (v)[i].note;                                 \
            it[n].id = (int)n + 1;                                    \
            n++;                                                      \
        }
    case AED_C_RULES: FROM(R) break;
    case AED_C_XPDR: FROM(X) break;
    case AED_C_ENGINE: FROM(M) break;
#undef FROM
    case AED_C_DEP:
    case AED_C_ARR: {
        const char *here = t->e.apt != NULL ? t->e.apt->icao : t->e.head.airport;
        if (here[0] && begins(here, now)) {
            it[n].text = here;
            it[n].note = "this airport";
            it[n].id = 1;
            n++;
        }
        break;
    }
    default: break;
    }
    edk_offer(&t->k, it, n);
}

/* ---- what buttons and menus do -------------------------------------------------------------------- */

static void copy(airtab *t)
{
    buf b;
    char z[60];
    long n = t->e.nmark > 0 ? (long)t->e.nmark : 0;
    buf_init(&b, 4u * SBX_FILE_MAX);
    if (aed_copy(&t->e, &b) == 0 && b.len > 0 && t->k.ctx->clip.copy != NULL) {
        t->k.ctx->clip.copy(t->k.ctx->clip.userdata, b.p, (int)b.len);
        count_words(z, sizeof z, n, " row copied.", " rows copied.");
        sbw_say(t->w, SBW_NOTE, n > 0 ? z : "The cell is copied.");
    }
    buf_free(&b);
}

static void paste(airtab *t, struct nk_rect at)
{
    struct nk_context *ctx = t->k.ctx;
    struct nk_text_edit ed;
    char why[AED_WHY], z[60], *mem = malloc(SBX_FILE_MAX);
    int n;
    if (mem == NULL || ctx->clip.paste == NULL) {
        free(mem);
        return;
    }
    nk_textedit_init_fixed(&ed, mem, SBX_FILE_MAX);
    ed.mode = NK_TEXT_EDIT_MODE_INSERT; /* it takes nothing as it begins */
    ctx->clip.paste(ctx->clip.userdata, &ed);
    if (ed.string.buffer.allocated == 0)
        air_refuse(t, at, "There is no text in the clipboard, or it is larger than 1 MB.");
    else {
        why[0] = '\0';
        if (t->at_new) { /* below everything */
            aed_mark_none(&t->e);
            if (t->e.nview > 0)
                aed_go(&t->e, t->e.nview - 1u, -1, 0);
        }
        n = aed_paste(&t->e, slice_make(mem, ed.string.buffer.allocated), why, sizeof why);
        if (n < 0)
            air_refuse(t, at, why[0] ? why : "That cannot be pasted here.");
        else {
            t->at_new = 0;
            t->reveal = 2;
            count_words(z, sizeof z, n, t->e.nmark > 0 ? " row pasted." : " cell pasted.", t->e.nmark > 0 ? " rows pasted." : " cells pasted.");
            sbw_say(t->w, SBW_GOOD, z);
        }
    }
    free(mem);
}

void air_do(airtab *t, int what, struct nk_rect at)
{
    aed *e = &t->e;
    char why[AED_WHY], z[60];
    int n;
    why[0] = '\0';
    aed_seal(e);
    switch (what) {
    case AM_NEW:
        if (t->at_new)
            n = aed_add(e, AED_C_CALLSIGN, "", 1, why, sizeof why);
        else
            n = aed_new(e);
        if (n == 0) {
            t->at_new = 0;
            t->reveal = 2;
            t->panel = AIR_ONE;
        } else
            air_refuse(t, at, why[0] ? why : "There is no room for more aircraft.");
        break;
    case AM_HEADING:
        if (t->at_new && e->nview > 0)
            aed_go(e, e->nview - 1u, -1, 0);
        if (aed_new_heading(e, "New heading") == 0) {
            t->at_new = 0;
            t->reveal = 1;
            t->low = AIR_TABLE;
            t->panel = AIR_ONE;
            edk_focus(&t->k, AF_HEADING_TEXT);
        }
        break;
    case AM_DUPLICATE:
        if (!t->at_new && aed_duplicate(e) == 0)
            t->reveal = 2;
        else
            air_refuse(t, at, "Choose an aircraft first.");
        break;
    case AM_DELETE:
        n = e->nmark > 0 ? (int)e->nmark : 1;
        if (t->at_new || aed_delete(e) != 0)
            air_refuse(t, at, "Choose a row first.");
        else {
            t->reveal = 1;
            t->at_new = e->nview == 0;
            count_words(z, sizeof z, n, " row deleted. Undo brings it back.", " rows deleted. Undo brings them back.");
            sbw_say(t->w, SBW_NOTE, z);
        }
        break;
    case AM_CLEAR:
        if (!t->at_new && aed_clear(e, (aed_col)e->col) != 0)
            air_refuse(t, at, "This cell cannot be empty.");
        break;
    case AM_FILL:
        n = aed_fill_down(e, (aed_col)e->col, why, sizeof why);
        if (n < 0)
            air_refuse(t, at, why[0] ? why : "Choose several rows first: Shift and the arrows, or drag over them.");
        else {
            count_words(z, sizeof z, n, " cell filled: ", " cells filled: ");
            air_words(why, sizeof why, z, aed_col_name((aed_col)e->col), ".");
            sbw_say(t->w, SBW_NOTE, why);
        }
        break;
    case AM_UP:
    case AM_DOWN:
        if (e->sort >= 0)
            air_refuse(t, at, "The table is sorted. Go back to the order of the file first: click # at its top left.");
        else if (aed_move(e, what == AM_DOWN) == 0)
            t->reveal = 1;
        break;
    case AM_COPY: copy(t); break;
    case AM_CUT:
        if (t->at_new)
            break;
        if (e->nmark == 0)
            aed_mark(e, e->cur, 1);
        copy(t);
        (void)aed_delete(e);
        t->at_new = e->nview == 0;
        t->reveal = 1;
        break;
    case AM_PASTE: paste(t, at); break;
    case AM_ALL:
        aed_mark_all(e);
        t->at_new = e->nview == 0;
        break;
    case AM_SORT_FILE:
        aed_sort(e, -1, 0);
        t->reveal = 1;
        break;
    case AM_SORT_UP:
    case AM_SORT_DOWN:
        aed_sort(e, t->menu_col, what == AM_SORT_DOWN);
        t->reveal = 1;
        break;
    case AM_SORT_KEEP:
        if (aed_sort_apply(e) == 0) {
            sbw_say(t->w, SBW_NOTE, "The file has this order now.");
            t->reveal = 1;
        }
        break;
    case AM_HIDE: air_column(t, t->menu_col, 0); break;
    case AM_CENTRE:
        if (!t->at_new)
            air_see(t, e->cur, 1);
        break;
    default:
        if (what >= AM_SHOW)
            air_column(t, what - AM_SHOW, 1);
        else if (what >= AM_FIX && what < AM_FIX + t->menu_issues) {
            aed_check(e);
            if (aed_fix(e, &t->menu_issue[what - AM_FIX]) < 0)
                air_refuse(t, at, "That problem is gone already, or it cannot be fixed this way.");
        }
        break;
    }
}

/* ---- the panel: the aircraft chosen --------------------------------------------------------------------- */

/* What all that are chosen have in a column; *same 0: they differ. */
static void common(const airtab *t, aed_col c, char *out, size_t cap, int *same)
{
    char z[AED_CELL];
    size_t i;
    aed_get(&t->e, subject(t), c, out, cap);
    *same = 1;
    for (i = 0; i < t->e.nview && t->e.nmark > 1 && *same; i++)
        if (aed_marked(&t->e, i) && aed_aircraft(&t->e, i) != NULL) {
            aed_get(&t->e, i, c, z, sizeof z);
            *same = strcmp(z, out) == 0;
        }
    if (!*same)
        out[0] = '\0';
}

static void field(airtab *t, struct nk_rect r, aed_col c, const char *hint, int flags)
{
    char z[AED_CELL];
    int same;
    const char *typed = edk_typing(&t->k, AF_ONE + (int)c);
    common(t, c, z, sizeof z, &same);
    if (typed != NULL && !(flags & EDK_MULTI))
        air_suggest(t, c, strcmp(typed, z) == 0 ? "" : typed);
    (void)edk_field(&t->k, AF_ONE + (int)c, r, z, same ? hint : "various", flags);
}

static void unit(airtab *t, struct nk_rect r, const char *z) { edk_label(&t->k, r, z, t->k.f.f->ui, GW_DIM, 0); }

/* The stands as a menu. */
static void stand_menu(airtab *t, struct nk_rect at)
{
    stand *v;
    size_t n = stands(t, &v), i;
    edk_item *it = calloc(n + 1u, sizeof *it);
    char (*note)[40] = calloc(n + 1u, sizeof *note);
    const sbx_acdef *d = shown(t);
    for (i = 0; it != NULL && note != NULL && i < n; i++) {
        gm_str s;
        it[i].text = v[i].name;
        gm_str_init(&s, note[i], sizeof note[i]);
        if (v[i].who != NULL) {
            gm_str_puts(&s, "taken by ");
            gm_str_puts(&s, v[i].who);
        } else if (v[i].fits) {
            gm_str_puts(&s, "size ");
            gm_str_putc(&s, v[i].fits);
        }
        it[i].note = note[i];
        it[i].id = sbx_apt_find(t->e.apt, SBX_PARKING, v[i].name, NULL) + 1;
        it[i].flags = (d != NULL && d->at == SBX_AT_PARKING && strcmp(d->at_name, v[i].name) == 0 ? EDK_MARK : 0) |
                      (i > 0 && v[i].who != NULL && v[i - 1u].who == NULL ? EDK_LINE : 0);
    }
    if (it != NULL && note != NULL && n > 0)
        edk_menu(&t->k, AO_STAND, at, it, n, 200.0f);
    else
        air_refuse(t, at, "This airport has no stands.");
    free(it);
    free(note);
    free(v);
}

static void runway_menu(airtab *t, struct nk_rect at, int owner, const char *now)
{
    edk_item it[40];
    const sbx_apt *a = t->e.apt;
    size_t i, n = 0;
    int end;
    memset(it, 0, sizeof it);
    for (i = 0; a != NULL && i < a->ns; i++)
        for (end = 0; end < 2 && n < 40u; end++)
            if (a->s[i].kind == SBX_RUNWAY) {
                it[n].text = end ? a->s[i].name2 : a->s[i].name;
                it[n].flags = strcmp(it[n].text, now) == 0 ? EDK_MARK : 0;
                it[n++].id = (int)i * 2 + end + 1;
            }
    if (n > 0)
        edk_menu(&t->k, owner, at, it, n, 90.0f);
    else
        air_refuse(t, at, "This airport has no runway.");
}

static const char *runway_picked(airtab *t, int owner)
{
    int id = edk_picked(&t->k, owner);
    const sbx_apt *a = t->e.apt;
    if (id <= 0 || a == NULL || (size_t)((id - 1) / 2) >= a->ns)
        return NULL;
    return (id - 1) % 2 ? a->s[(id - 1) / 2].name2 : a->s[(id - 1) / 2].name;
}

/* A runway to begin with: the one others are on final for, or the first. */
static const char *some_runway(const airtab *t)
{
    const sbx_apt *a = t->e.apt;
    size_t i;
    for (i = 0; i < t->e.d.n; i++)
        if (t->e.d.e[i].is_ac && t->e.d.e[i].ac.at == SBX_AT_FINAL)
            return t->e.d.e[i].ac.at_name;
    for (i = 0; a != NULL && i < a->ns; i++)
        if (a->s[i].kind == SBX_RUNWAY)
            return a->s[i].name;
    return "";
}

/* How it is placed, always in three rows, whatever is chosen. */
static void place(airtab *t)
{
    static const char *const AT[] = {"Stand", "Final", "Radial", "Free"};
    static const int KIND[] = {SBX_AT_PARKING, SBX_AT_FINAL, SBX_AT_RADIAL, SBX_AT_POSITION};
    edk *k = &t->k;
    aed *e = &t->e;
    const sbx_acdef *d = shown(t);
    struct nk_rect r, q;
    char z[80], why[AED_WHY];
    const char *rw;
    int i, now = 0, many = air_chosen(t) > 1u, id;
    aed_update(e);
    d = shown(t);
    for (i = 0; i < 4; i++)
        now = d->at == KIND[i] ? i : now;
    r = edk_line(k, 28.0f);
    i = edk_choices(k, r, AT, 4, now);
    why[0] = '\0';
    if (i >= 0 && e->apt == NULL && i != 3)
        air_refuse(t, r, "The airport is needed for that. Choose it on the map.");
    else if (i >= 0 && (i != now || many)) {
        aed_seal(e);
        if (i == 0) {
            char s[SBX_NAME_MAX + 1];
            aed_next_stand(e, "", d->type, s);
            if (s[0] == '\0' || aed_place_stand(e, s, why, sizeof why) != 0)
                air_refuse(t, r, s[0] ? why : "No stand is free.");
        } else if (i == 1) {
            if (aed_place_final(e, some_runway(t), 8.0, many ? 4.0 : 0.0, why, sizeof why) != 0)
                air_refuse(t, r, why);
            t->every_nm = many ? 4.0 : 0.0;
        } else if (i == 2) {
            if (aed_place_radial(e, 360.0, 10.0, e->apt->pattern_ft > 0.0 ? e->apt->pattern_ft + 1000.0 : e->apt->field_ft + 2500.0, why, sizeof why) != 0)
                air_refuse(t, r, why);
        } else if (aed_place_free(e, why, sizeof why) != 0)
            air_refuse(t, r, why);
        aed_seal(e);
        t->reveal = 2;
        aed_update(e);
        d = shown(t);
        for (i = 0; i < 4; i++)
            now = d->at == KIND[i] ? i : now;
    }
    if (now == 0) {
        r = edk_row(k, "Stand");
        q = edk_part(r, 0, 2);
        if (edk_drop_button(k, q, d->at_name, EDK_PLAIN, e->apt != NULL, e->apt != NULL ? "Choose another one; you can also drag it on the map" : "The airport is needed for that"))
            stand_menu(t, q);
        if (edk_button(k, edk_part(r, 1, 2), "Next free", EDK_PLAIN, e->apt != NULL, "The next free stand that fits its type")) {
            char s[SBX_NAME_MAX + 1];
            aed_next_stand(e, d->at_name, d->type, s);
            if (s[0] == '\0' || aed_place_stand(e, s, why, sizeof why) != 0)
                air_refuse(t, r, s[0] ? why : "No other stand is free.");
            aed_seal(e);
            t->reveal = 2;
            return;
        }
        r = edk_row(k, "Heading");
        number(z, sizeof z, d->heading, 0);
        (void)edk_field(k, AF_HDG, edk_part(r, 0, 2), d->have_heading ? z : "", z, 0);
        unit(t, edk_part(r, 1, 2), d->have_heading ? "\xc2\xb0 magnetic" : "of the stand");
        r = edk_row(k, "");
        unit(t, r, many ? "The others: next free ones" : "It stands there, ready to go");
    } else if (now == 1) {
        r = edk_row(k, "Runway");
        q = nk_rect(r.x, r.y, 62.0f, r.h);
        if (edk_drop_button(k, q, d->at_name, EDK_PLAIN, e->apt != NULL, "The runway it is on final for"))
            runway_menu(t, q, AO_RUNWAY, d->at_name);
        miles(z, sizeof z, d->at_nm);
        (void)edk_field(k, AF_NM, nk_rect(r.x + 68.0f, r.y, 54.0f, r.h), z, "8", 0);
        unit(t, nk_rect(r.x + 128.0f, r.y, r.w - 128.0f, r.h), "nm out");
        r = edk_row(k, "Height");
        number(z, sizeof z, d->alt_ft, 0);
        (void)edk_field(k, AF_ALT, nk_rect(r.x, r.y, 62.0f, r.h), d->have_alt ? z : "", z, 0);
        unit(t, nk_rect(r.x + 68.0f, r.y, r.w - 68.0f, r.h), d->have_alt ? "ft" : "ft, on the glide path");
        r = edk_row(k, many ? "Spacing" : "Speed");
        if (many) {
            miles(z, sizeof z, t->every_nm);
            (void)edk_field(k, AF_EVERY_NM, nk_rect(r.x, r.y, 62.0f, r.h), z, "4", 0);
            unit(t, nk_rect(r.x + 68.0f, r.y, r.w - 68.0f, r.h), "nm behind another");
        } else {
            number(z, sizeof z, d->speed_kt, 0);
            (void)edk_field(k, AF_SPEED, nk_rect(r.x, r.y, 62.0f, r.h), d->have_speed ? z : "", z, 0);
            unit(t, nk_rect(r.x + 68.0f, r.y, r.w - 68.0f, r.h), d->have_speed ? "kt" : "kt, as usual");
        }
    } else {
        char lat[24];
        gm_str s;
        if (now == 2) {
            r = edk_row(k, "Bearing");
            number(z, sizeof z, d->at_bearing, 0);
            (void)edk_field(k, AF_BEARING, nk_rect(r.x, r.y, 46.0f, r.h), z, "360", 0);
            unit(t, nk_rect(r.x + 50.0f, r.y, 14.0f, r.h), "\xc2\xb0");
            miles(z, sizeof z, d->at_nm);
            (void)edk_field(k, AF_NM, nk_rect(r.x + 66.0f, r.y, 50.0f, r.h), z, "8", 0);
            unit(t, nk_rect(r.x + 122.0f, r.y, r.w - 122.0f, r.h), "nm out");
        } else {
            r = edk_row(k, "Position");
            gm_str_init(&s, z, sizeof z);
            gm_str_fixed(&s, d->pos.lat, 5);
            gm_str_putc(&s, ' ');
            number(lat, sizeof lat, d->pos.lon, 5);
            gm_str_puts(&s, lat);
            (void)edk_field(k, AF_POS, r, z, "53.42 -6.27", 0);
        }
        r = edk_row(k, "Height");
        number(z, sizeof z, d->alt_ft, 0);
        (void)edk_field(k, AF_ALT, nk_rect(r.x, r.y, 62.0f, r.h), z, "0", 0);
        unit(t, nk_rect(r.x + 66.0f, r.y, 20.0f, r.h), "ft");
        number(z, sizeof z, d->speed_kt, 0);
        (void)edk_field(k, AF_SPEED, nk_rect(r.x + 90.0f, r.y, 46.0f, r.h), z, "0", 0);
        unit(t, nk_rect(r.x + 142.0f, r.y, r.w - 142.0f, r.h), "kt");
        r = edk_row(k, "Heading");
        number(z, sizeof z, d->heading, 0);
        (void)edk_field(k, AF_HDG, nk_rect(r.x, r.y, 62.0f, r.h), z, "360", 0);
        unit(t, nk_rect(r.x + 68.0f, r.y, r.w - 68.0f, r.h), "\xc2\xb0 magnetic");
    }
    id = edk_picked(k, AO_STAND);
    if (id > 0 && e->apt != NULL && (size_t)id <= e->apt->ns) {
        aed_seal(e);
        gw_copy(z, sizeof z, e->apt->s[id - 1].name);
        if (aed_place_stand(e, z, why, sizeof why) != 0)
            air_refuse(t, edk_row(k, ""), why);
        aed_seal(e);
        t->reveal = 2;
    }
    rw = runway_picked(t, AO_RUNWAY);
    d = shown(t);
    if (rw != NULL && d != NULL) {
        aed_seal(e);
        (void)aed_place_final(e, rw, d->at == SBX_AT_FINAL ? d->at_nm : 8.0, many ? t->every_nm : 0.0, why, sizeof why);
        aed_seal(e);
        t->reveal = 2;
    }
}

static void commands(airtab *t)
{
    edk *k = &t->k;
    aed *e = &t->e;
    const sbx_acdef *d = shown(t);
    size_t i, n = d->ncmd;
    struct nk_rect r;
    if (air_chosen(t) > 1u) {
        field(t, edk_line(k, 28.0f), AED_C_DO, "taxi A B 27; hold", 0);
        edk_words(k, "Several with ; between them. All that are chosen get them.", GW_DIM, 0);
        return;
    }
    for (i = 0; i <= n && i < SBX_AIR_MAX_DO; i++) {
        int is = i < n;
        const char *typed = edk_typing(k, AF_CMD + (int)i);
        r = edk_line(k, 28.0f);
        edk_label(k, nk_rect(r.x, r.y, 16.0f, r.h), "", k->f.f->small, GW_FAINT, 0);
        if (typed != NULL)
            suggest_commands(t, typed);
        (void)edk_field(k, AF_CMD + (int)i, nk_rect(r.x, r.y, r.w - (is ? 78.0f : 0.0f), r.h), is ? d->cmd[i] : "", is ? "" : n ? "And then" : "taxi A B 27", 0);
        d = shown(t); /* leaving a field can have changed it */
        if (d == NULL || d->ncmd != n)
            break;
        if (is) {
            if (edk_icon_button(k, nk_rect(r.x + r.w - 74.0f, r.y, 24.0f, r.h), EDK_UP_ARROW, i > 0, "Earlier") && aed_move_command(e, subject(t), i, 0) == 0)
                break;
            if (edk_icon_button(k, nk_rect(r.x + r.w - 49.0f, r.y, 24.0f, r.h), EDK_DOWN_ARROW, i + 1u < n, "Later") && aed_move_command(e, subject(t), i, 1) == 0)
                break;
            if (edk_icon_button(k, nk_rect(r.x + r.w - 24.0f, r.y, 24.0f, r.h), EDK_CROSS, 1, "Remove it")) {
                char why[AED_WHY];
                (void)aed_set_command(e, subject(t), i, "", why, sizeof why);
                break;
            }
        }
    }
}

static void own_problems(airtab *t)
{
    edk *k = &t->k;
    aed *e = &t->e;
    size_t i, n = 0;
    int entry = e->cur < e->nview ? (int)e->view[e->cur] : -1;
    char label[80];
    if (e->checked != e->rev || entry < 0)
        return;
    for (i = 0; i < e->issues.n && n < 6u; i++) {
        const sbx_issue x = e->issues.v[i];
        struct nk_rect r;
        float h, w;
        int can;
        if (x.surface != entry)
            continue;
        if (n++ == 0)
            edk_head(k, "What is wrong with it");
        can = aed_fix_label(e, &x, label, sizeof label);
        w = k->pw - 14.0f;
        h = edk_wrap(k->cv, k->f.f->small, x.text, 0, 0, w, 0, GW_DIM, 0);
        r = edk_line(k, h);
        gw_dot(k->cv, r.x + 4.0f, r.y + 8.0f, 3.0f, x.severity == SBX_ERROR ? GW_ERR : x.severity == SBX_WARN ? GW_WARN : GW_DIM);
        (void)edk_wrap(k->cv, k->f.f->small, x.text, r.x + 14.0f, r.y, w, 0, GW_TEXT, 1);
        if (can == 1) {
            r = edk_line(k, 26.0f);
            if (edk_button(k, nk_rect(r.x + 14.0f, r.y, r.w - 14.0f, r.h), label, EDK_PLAIN, 1, NULL)) {
                (void)aed_fix(e, &x);
                t->reveal = 1;
                return;
            }
        }
    }
}

static void panel_one(airtab *t)
{
    static const char *const RULES[] = {"IFR", "VFR", "SVFR", "DVFR"}, *const MODE[] = {"Normal", "Standby"};
    edk *k = &t->k;
    aed *e = &t->e;
    const sbx_acdef *d = shown(t);
    char z[AED_CELL], why[AED_WHY];
    size_t many = air_chosen(t);
    struct nk_rect r;
    int i, same;
    why[0] = '\0';
    if (d == NULL) {
        const sbx_air_entry *x = t->at_new ? NULL : aed_row(e, e->cur);
        if (x != NULL) { /* a heading */
            edk_head(k, "Heading");
            k->about = (unsigned long)air_id(t, e->cur) * 2ul;
            (void)edk_field(k, AF_HEADING_TEXT, edk_line(k, 130.0f), x->text, "", EDK_MULTI);
            edk_words(k, "Words between groups of aircraft, for the people who read the scenario.", GW_DIM, 0);
            return;
        }
        edk_head(k, "One more aircraft");
        edk_words(k, "The cursor is in the empty row at the end. Type a callsign there, or a type, or a place: the rest is filled in like the one above. "
                     "Or double-click a free stand on the map.", GW_DIM, 0);
        edk_space(k, 4.0f);
        r = edk_line(k, 28.0f);
        if (edk_button(k, edk_part(r, 0, 2), "New aircraft", EDK_PLAIN, 1, "One like the last, on the next free stand (Insert)"))
            air_do(t, AM_NEW, edk_part(r, 0, 2));
        else if (edk_button(k, edk_part(r, 1, 2), "Add many", EDK_PLAIN, 1, "Departures, arrivals, circuits by the dozen"))
            t->panel = AIR_MANY;
        return;
    }
    k->about = about(t);
    if (many > 1u) {
        count_words(z, sizeof z, (long)many, "", " aircraft chosen");
        edk_head(k, z);
        r = edk_row(k, "Callsign");
        unit(t, r, "each has its own");
    } else {
        edk_head(k, "Aircraft");
        field(t, edk_row(k, "Callsign"), AED_C_CALLSIGN, "EIN123", 0);
    }
    r = edk_row(k, "Type");
    field(t, nk_rect(r.x, r.y, 72.0f, r.h), AED_C_TYPE, "A320", 0);
    d = shown(t);
    if (d == NULL)
        return;
    common(t, AED_C_TYPE, z, sizeof z, &same);
    if (same) {
        air_type_words(d->type, z, sizeof z);
        if (z[0] == '\0')
            gw_copy(z, sizeof z, "flies like a usual one");
        edk_label(k, nk_rect(r.x + 78.0f, r.y, r.w - 78.0f, r.h), z, k->f.f->small, GW_DIM, 0);
    }
    common(t, AED_C_RULES, z, sizeof z, &same);
    i = !same ? -1 : d->rules == 'I' ? 0 : d->rules == 'V' ? 1 : d->rules == 'S' ? 2 : 3;
    i = edk_choices(k, edk_line(k, 28.0f), RULES, 4, i);
    if (i >= 0) {
        (void)aed_set_marked(e, AED_C_RULES, RULES[i], why, sizeof why);
        return;
    }
    edk_head(k, "Where it is");
    place(t);
    d = shown(t);
    if (d == NULL)
        return;
    edk_head(k, "Flight plan");
    r = edk_row(k, "From, to");
    field(t, edk_part(r, 0, 2), AED_C_DEP, "EIDW", 0);
    field(t, edk_part(r, 1, 2), AED_C_ARR, "EGLL", 0);
    r = edk_row(k, "Cruise");
    field(t, edk_part(r, 0, 2), AED_C_CRUISE, "FL350", 0);
    unit(t, edk_part(r, 1, 2), "FL or feet");
    edk_label(k, edk_line(k, 16.0f), "Route", k->f.f->ui, GW_DIM, 0);
    field(t, edk_line(k, 48.0f), AED_C_ROUTE, "", EDK_MULTI);
    field(t, edk_row(k, "Remarks"), AED_C_REMARKS, "", 0);
    edk_head(k, "Transponder");
    r = edk_line(k, 28.0f);
    field(t, nk_rect(r.x, r.y, 72.0f, r.h), AED_C_SQUAWK, "none", 0);
    common(t, AED_C_XPDR, z, sizeof z, &same);
    d = shown(t);
    if (d == NULL)
        return;
    i = edk_choices(k, nk_rect(r.x + 82.0f, r.y, r.w - 82.0f, r.h), MODE, 2, !same ? -1 : d->mode == 'S');
    if (i >= 0) {
        (void)aed_set_marked(e, AED_C_XPDR, i ? "standby" : "normal", why, sizeof why);
        return;
    }
    edk_head(k, "When it joins");
    if (many > 1u) {
        r = edk_row(k, "The first");
        aed_put_time(d->delay_s, z, sizeof z);
        (void)edk_field(k, AF_FIRST_S, nk_rect(r.x, r.y, 72.0f, r.h), z, "0:00", 0);
        unit(t, nk_rect(r.x + 78.0f, r.y, r.w - 78.0f, r.h), "after the start");
        r = edk_row(k, "Each other");
        aed_put_time(t->every_s, z, sizeof z);
        (void)edk_field(k, AF_EVERY_S, nk_rect(r.x, r.y, 72.0f, r.h), z, "0:00", 0);
        unit(t, nk_rect(r.x + 78.0f, r.y, r.w - 78.0f, r.h), "later");
    } else {
        r = edk_row(k, "After");
        field(t, nk_rect(r.x, r.y, 72.0f, r.h), AED_C_AFTER, "0:00", 0);
        unit(t, nk_rect(r.x + 78.0f, r.y, r.w - 78.0f, r.h), "min:sec");
    }
    edk_head(k, "First commands");
    commands(t);
    d = shown(t);
    if (d == NULL)
        return;
    edk_head(k, "Note");
    field(t, edk_line(k, 28.0f), AED_C_NOTE, "for you", 0);
    if (many < 2u)
        own_problems(t);
}

/* ---- the panel: many at once ------------------------------------------------------------------------- */

static void gen_kind(airtab *t, aed_gen_kind kind)
{
    static const char *const HEAD[] = {"Departures", "Arrivals", "Circuits"};
    char rw[SBX_NAME_MAX + 1];
    aed_gen_defaults(&t->e, kind, &t->g);
    if (t->g.runway[0] == '\0') {
        gw_copy(rw, sizeof rw, some_runway(t));
        gw_copy(t->g.runway, sizeof t->g.runway, rw);
    }
    gw_copy(t->g_heading, sizeof t->g_heading, HEAD[kind]);
    t->g_ready = 1;
}

/* What would be made, with what is typed at this moment. */
static void preview(airtab *t)
{
    aed_gen g = t->g;
    char why[AED_WHY], head[sizeof t->g_heading];
    memcpy(head, t->g_heading, sizeof head);
    if (t->k.ed >= AF_GEN && t->k.ed < AG_HEADING)
        (void)gen_field(t, &g, t->k.ed, t->k.text, why, sizeof why);
    memcpy(t->g_heading, head, sizeof head);
    if (t->made_gen == t->e.apt_gen && t->made_rev == t->e.rev && t->made_ready && memcmp(&g, &t->made_g, sizeof g) == 0)
        return;
    if (t->have_made)
        sbx_air_free(&t->made);
    t->made_why[0] = '\0';
    t->have_made = aed_generate(&t->e, &g, &t->made, t->made_why, sizeof t->made_why) == 0;
    if (t->have_made && t->e.apt != NULL)
        (void)sbx_air_resolve(&t->made, t->e.apt, NULL);
    t->made_ready = 1;
    t->made_g = g;
    t->made_rev = t->e.rev;
    t->made_gen = t->e.apt_gen;
}

static void gen_text(airtab *t, const char *label, int id, const char *value, const char *hint)
{
    (void)edk_field(&t->k, id, edk_row(&t->k, label), value, hint, 0);
}

static void panel_many(airtab *t)
{
    static const char *const KIND[] = {"Departures", "Arrivals", "Circuits"}, *const HOW[] = {"All there", "One by one"},
                      *const TURN[] = {"Left", "Right"}, *const LAND[] = {"Touch and go", "Full stop"};
    edk *k = &t->k;
    aed_gen *g = &t->g;
    struct nk_rect r, q;
    char z[160];
    const char *rw;
    float gap = 0.0f;
    int i;
    size_t n;
    if (!t->g_ready)
        gen_kind(t, AED_G_DEPARTURES);
    k->about = 0;
    edk_head(k, "Many aircraft in one go");
    i = edk_choices(k, edk_line(k, 28.0f), KIND, 3, (int)g->kind);
    if (i >= 0)
        gen_kind(t, (aed_gen_kind)i);
    r = edk_row(k, "How many");
    number(z, sizeof z, g->count, 0);
    (void)edk_field(k, AG_COUNT, nk_rect(r.x, r.y, 54.0f, r.h), z, "8", 0);
    if (g->kind != AED_G_DEPARTURES) {
        unit(t, nk_rect(r.x + 62.0f, r.y, 52.0f, r.h), "runway");
        q = nk_rect(r.x + r.w - 66.0f, r.y, 66.0f, r.h);
        if (edk_drop_button(k, q, g->runway[0] ? g->runway : "-", EDK_PLAIN, t->e.apt != NULL, "Where they land"))
            runway_menu(t, q, AO_GEN_RWY, g->runway);
    } else
        unit(t, nk_rect(r.x + 62.0f, r.y, r.w - 62.0f, r.h), "on free stands");
    rw = runway_picked(t, AO_GEN_RWY);
    if (rw != NULL)
        gw_copy(g->runway, sizeof g->runway, rw);
    if (g->kind != AED_G_PATTERN) {
        gen_text(t, "Airlines", AG_AIRLINES, g->airlines, "those of the airport");
        gen_text(t, "Types", AG_TYPES, g->types, "usual ones");
        gen_text(t, g->kind == AED_G_DEPARTURES ? "They go to" : "They are from", AG_PLACES, g->places, "in reach");
        r = edk_row(k, "Jets, props");
        number(z, sizeof z, g->jets, 0);
        (void)edk_field(k, AG_JETS, edk_part(r, 0, 3), z, "0", 0);
        edk_tip(k, edk_part(r, 0, 3), "Parts of the mix: jets");
        number(z, sizeof z, g->turboprops, 0);
        (void)edk_field(k, AG_TURBOPROPS, edk_part(r, 1, 3), z, "0", 0);
        edk_tip(k, edk_part(r, 1, 3), "Parts of the mix: turboprops");
        number(z, sizeof z, g->props, 0);
        (void)edk_field(k, AG_PROPS, edk_part(r, 2, 3), z, "0", 0);
        edk_tip(k, edk_part(r, 2, 3), "Parts of the mix: pistons");
    } else {
        gen_text(t, "Types", AG_TYPES, g->types, "usual ones");
        i = edk_choices(k, edk_row(k, "Turns"), TURN, 2, g->right);
        g->right = i >= 0 ? i : g->right;
        i = edk_choices(k, edk_line(k, 28.0f), LAND, 2, g->land);
        g->land = i >= 0 ? i : g->land;
        gap += 34.0f;
    }
    if (g->kind == AED_G_ARRIVALS) {
        i = edk_choices(k, edk_line(k, 28.0f), HOW, 2, g->all_there ? 0 : 1);
        g->all_there = i >= 0 ? i == 0 : g->all_there;
        r = edk_row(k, "First at");
        miles(z, sizeof z, g->first_nm);
        (void)edk_field(k, AG_FIRST_NM, nk_rect(r.x, r.y, 54.0f, r.h), z, "8", 0);
        unit(t, nk_rect(r.x + 60.0f, r.y, r.w - 60.0f, r.h), "nm from the runway");
        r = edk_row(k, "Spacing");
        miles(z, sizeof z, g->every_nm);
        (void)edk_field(k, AG_EVERY_NM, nk_rect(r.x, r.y, 54.0f, r.h), z, "5", 0);
        unit(t, nk_rect(r.x + 60.0f, r.y, r.w - 60.0f, r.h), "nm behind another");
    } else {
        r = edk_row(k, "First after");
        aed_put_time(g->first_s, z, sizeof z);
        (void)edk_field(k, AG_FIRST_S, nk_rect(r.x, r.y, 54.0f, r.h), z, "0:00", 0);
        unit(t, nk_rect(r.x + 60.0f, r.y, r.w - 60.0f, r.h), "min:sec");
        r = edk_row(k, "Others every");
        aed_put_time(g->every_s, z, sizeof z);
        (void)edk_field(k, AG_EVERY_S, nk_rect(r.x, r.y, 54.0f, r.h), z, "0:00", 0);
        unit(t, nk_rect(r.x + 60.0f, r.y, r.w - 60.0f, r.h), g->every_s ? "min:sec" : "all at once");
        gap += 34.0f;
    }
    r = edk_row(k, "Squawk from");
    z[0] = '\0';
    if (g->squawk) {
        gm_str s;
        gm_str_init(&s, z, sizeof z);
        gm_str_zpad(&s, (unsigned)g->squawk, 4);
    }
    (void)edk_field(k, AG_SQUAWK, nk_rect(r.x, r.y, 54.0f, r.h), z, "none", 0);
    unit(t, nk_rect(r.x + 60.0f, r.y, r.w - 60.0f, r.h), "and counting");
    gen_text(t, "Heading", AG_HEADING, t->g_heading, "none");
    preview(t);
    n = t->have_made ? sbx_air_count(&t->made) : 0;
    edk_space(k, 4.0f + gap); /* the buttons are at the same place for all three */
    r = edk_line(k, 28.0f);
    count_words(z, sizeof z, (long)n, "Add it", "");
    if (n != 1)
        air_words(z, sizeof z, "Add these", "", "");
    if (edk_button(k, nk_rect(r.x, r.y, r.w - 96.0f, r.h), z, EDK_PRIMARY, n > 0, n > 0 ? "At the end of the table. One Undo takes all of them away again." : t->made_why)) {
        aed_seal(&t->e);
        if (aed_take(&t->e, &t->made, t->g_heading) == 0) {
            t->at_new = 0;
            t->reveal = 1;
            t->g.seed++;
            count_words(z, sizeof z, (long)n, " aircraft added.", " aircraft added.");
            sbw_say(t->w, SBW_GOOD, z);
        }
        return;
    }
    if (edk_button(k, nk_rect(r.x + r.w - 90.0f, r.y, 90.0f, r.h), "Other ones", EDK_PLAIN, n > 0, "The same mix, other aircraft"))
        g->seed++;
    if (!t->have_made) {
        edk_words(k, t->made_why, GW_ERR, 0);
        return;
    }
    {
        gm_str s;
        gm_str_init(&s, z, sizeof z);
        gm_str_u64(&s, (uint64_t)n);
        gm_str_puts(&s, " aircraft");
        if (n < (size_t)t->made_g.count) {
            gm_str_puts(&s, " of ");
            gm_str_u64(&s, (uint64_t)t->made_g.count);
            gm_str_puts(&s, ": no more stands are free");
        }
        edk_label(k, edk_line(k, 18.0f), z, k->f.f->small, n < (size_t)t->made_g.count ? GW_WARN : GW_DIM, 0);
    }
    k->py -= 2.0f;
    for (i = 0; (size_t)i < t->made.n; i++) {
        const sbx_acdef *d = &t->made.e[i].ac;
        char at[60], w[24];
        float x;
        if (!t->made.e[i].is_ac)
            continue;
        r = edk_line(k, 16.0f);
        k->py -= 2.0f;
        x = r.x;
        edk_label(k, nk_rect(x, r.y, 66.0f, r.h), d->callsign, k->f.f->small, GW_TEXT, 0);
        edk_label(k, nk_rect(x + 66.0f, r.y, 42.0f, r.h), d->type, k->f.f->small, GW_DIM, 0);
        aed_put_place(d, at, sizeof at);
        aed_put_time(d->delay_s, w, sizeof w);
        edk_label(k, nk_rect(x + 108.0f, r.y, r.w - 108.0f - 44.0f, r.h), at, k->f.f->small, GW_DIM, 0);
        edk_label(k, nk_rect(r.x + r.w - 44.0f, r.y, 44.0f, r.h), w[0] ? w : d->at == SBX_AT_PARKING ? d->arr : d->dep, k->f.f->small, GW_DIM, 1);
    }
}

/* ---- the panel: the file as a whole ------------------------------------------------------------------- */

static void take_session(void *ud)
{
    airtab *t = ud;
    const sbxc_view *v = sbxc_get(sbw_box(t->w));
    uint32_t gen = 0;
    const sbx_apt *apt = sbw_apt(t->w, SBW_APT_SESSION, &gen);
    sbx_air a;
    size_t i;
    char z[80];
    sbx_air_init(&a);
    for (i = 0; i < v->nac; i++) {
        const v2_sbx_aircraft *s = &v->ac[i];
        sbx_acdef d;
        sbx_acdef_init(&d);
        gw_copy(d.callsign, sizeof d.callsign, s->callsign);
        gw_copy(d.type, sizeof d.type, s->type);
        d.engine = strchr("PTJH", (char)s->engine) != NULL && s->engine ? (char)s->engine : 'J';
        d.rules = strchr("VIDS", (char)s->rules) != NULL && s->rules ? (char)s->rules : 'I';
        gw_copy(d.dep, sizeof d.dep, s->dep);
        gw_copy(d.arr, sizeof d.arr, s->arr);
        d.cruise_ft = (int)s->cruise_ft;
        gw_copy(d.route, sizeof d.route, s->route);
        gw_copy(d.remarks, sizeof d.remarks, s->remarks);
        d.squawk = (int)s->squawk;
        d.mode = s->xpdr == SBX_XPDR_STANDBY ? 'S' : 'N';
        d.pos.lat = (double)s->lat_e7 / 1e7;
        d.pos.lon = (double)s->lon_e7 / 1e7;
        d.alt_ft = s->alt_ft;
        d.speed_kt = s->gs_kt;
        d.heading = s->hdg > 0 && s->hdg <= 360 ? (double)s->hdg : 360.0;
        d.at = SBX_AT_POSITION;
        d.resolved = 1;
        (void)sbx_air_insert(&a, a.n, &d);
        sbx_acdef_free(&d);
    }
    no_source(t);
    if (apt != NULL) {
        (void)sbx_scenario_name_places(&a, apt);
        gw_copy(a.airport, sizeof a.airport, apt->icao);
    }
    i = sbx_air_count(&a);
    aed_reset(&t->e, &a, 0);
    begin_with(t);
    t->started = 1;
    t->offer = 0;
    edd_made(&t->d);
    if (apt != NULL && aed_set_airport(&t->e, apt) == 0) {
        t->src = AIR_FROM_SESSION;
        t->src_gen = gen;
        gw_copy(t->src_code, sizeof t->src_code, t->e.head.airport);
    }
    t->fit = 1;
    count_words(z, sizeof z, (long)i, " aircraft of the session, as it is now. It is not saved yet.",
                " aircraft of the session, as they are now. It is not saved yet.");
    sbw_say(t->w, SBW_GOOD, z);
}

static void session_button(airtab *t, struct nk_rect r)
{
    size_t n = sbxc_get(sbw_box(t->w))->nac;
    if (edk_button(&t->k, r, "Take the session's aircraft", EDK_PLAIN, n > 0,
                   n > 0 ? "A new scenario with what flies in the session now, to edit it or to begin there again" : "There is no session with aircraft in this window"))
        edd_then(&t->d, take_session);
}

void air_name_places(airtab *t)
{
    char z[80];
    int n = aed_name_places(&t->e);
    count_words(z, sizeof z, n, " place has its name now.", " places have their names now.");
    sbw_say(t->w, n > 0 ? SBW_GOOD : SBW_NOTE, n > 0 ? z : "None of them is on a stand or a final of this airport.");
    t->offer = 0;
}

static void panel_file(airtab *t)
{
    edk *k = &t->k;
    aed *e = &t->e;
    struct nk_rect r;
    char z[120];
    int n;
    k->about = 0;
    edk_head(k, "Scenario");
    (void)edk_field(k, AF_TITLE, edk_row(k, "Title"), e->head.title, "Evening rush", 0);
    (void)edk_field(k, AF_AIRPORT, edk_part(edk_row(k, "Airport"), 0, 2), e->head.airport, e->apt != NULL ? e->apt->icao : "EIDW", 0);
    r = edk_row(k, "Taken from");
    air_source_words(t, z, sizeof z);
    edk_label(k, nk_rect(r.x, r.y, r.w - 78.0f, r.h), z, k->f.f->small, e->apt != NULL ? GW_TEXT : GW_WARN, 0);
    edk_tip(k, nk_rect(r.x, r.y, r.w - 78.0f, r.h), t->src == AIR_FROM_FILE ? t->src_path : NULL);
    r = nk_rect(r.x + r.w - 72.0f, r.y, 72.0f, r.h);
    if (edk_drop_button(k, r, "Other", EDK_PLAIN, 1, "Another airport for this scenario"))
        air_source_menu(t, r);
    if (edk_check(k, edk_line(k, 24.0f), "Keep the airport in the file", e->head.embed, "The scenario then works alone, wherever it is opened. The file gets larger."))
        (void)aed_set_embed(e, !e->head.embed);
    edk_label(k, edk_line(k, 18.0f), "Briefing", k->f.f->ui, GW_DIM, 0);
    (void)edk_field(k, AF_BRIEF, edk_line(k, 150.0f), e->head.briefing != NULL ? e->head.briefing : "", "", EDK_MULTI);
    edk_words(k, "For the instructor: shown when the scenario is loaded.", GW_DIM, 0);
    edk_head(k, "Places");
    n = aed_unnamed(e);
    if (n > 0)
        count_words(z, sizeof z, n, " aircraft on the ground has coordinates only.", " aircraft on the ground have coordinates only.");
    else
        gw_copy(z, sizeof z, "All that stand have the name of their stand.");
    edk_words(k, z, GW_DIM, 0);
    if (edk_button(k, edk_line(k, 28.0f), "Name the places", EDK_PLAIN, n > 0 && e->apt != NULL,
                   n > 0 ? "Stands and finals by their names: they then stay right when the airport is corrected" : "There is nothing to name"))
        air_name_places(t);
    edd_server(&t->d, AF_SERVER);
    edk_head(k, "The session");
    session_button(t, edk_line(k, 28.0f));
}

/* ---- the panel ------------------------------------------------------------------------------------------ */

static int fix_label(void *ud, const sbx_issue *i, char *label, size_t cap) { return aed_fix_label(&((airtab *)ud)->e, i, label, cap); }

static void panel_problems(airtab *t, struct nk_rect r)
{
    aed *e = &t->e;
    size_t which = 0, i;
    int did;
    char z[80];
    if (t->can_of != e->checked) {
        t->can_of = e->checked;
        t->can = 0;
        for (i = 0; i < e->issues.n; i++)
            t->can += aed_fix_label(e, &e->issues.v[i], z, sizeof z) == 1;
    }
    did = edk_issues(&t->k, AO_ISSUES, r, &t->problems, &e->issues, t->can, &which);
    if (did == EDK_FIX_ALL || did == EDK_FIX_KIND) {
        size_t had = e->issues.n;
        int n = did == EDK_FIX_ALL ? aed_fix_all(e) : aed_fix_kind(e, e->issues.v[which].code);
        aed_check(e);
        n = n <= 0 ? 0 : had > e->issues.n ? (int)(had - e->issues.n) : 1;
        count_words(z, sizeof z, n, " problem fixed.", " problems fixed.");
        sbw_say(t->w, n > 0 ? SBW_GOOD : SBW_NOTE, z);
    } else if (did == EDK_FIX || did == EDK_SHOW) {
        sbx_issue x = e->issues.v[which];
        int rc = did == EDK_FIX ? aed_fix(e, &x) : 1;
        if (rc < 0)
            sbw_say(t->w, SBW_WARN, "That problem is gone already, or it cannot be fixed this way.");
        if (x.surface >= 0) {
            size_t row = aed_row_of(e, (size_t)x.surface);
            if (did == EDK_SHOW && row < e->nview) {
                air_go(t, row, aed_issue_col(x.code), 0);
                t->low = AIR_TABLE;
                air_see(t, row, 1);
            } else if (rc == 1) { /* the model has put the cursor where the user does it */
                t->at_new = 0;
                t->low = AIR_TABLE;
                t->reveal = 2;
            }
        } else if (rc == 1)
            t->panel = AIR_FILE;
    }
}

static void panel(airtab *t, struct nk_rect r)
{
    static const char *const NAME[AIR_PANELS] = {"Aircraft", "Add many", "Scenario", "Problems"};
    static const char *const ID[AIR_PANELS] = {"air-one", "air-many", "air-file", ""};
    edk *k = &t->k;
    struct nk_rect in = nk_rect(r.x + 1.0f, r.y + 38.0f, r.w - 1.0f, r.h - 38.0f);
    struct nk_color dot[AIR_PANELS];
    int i;
    memset(dot, 0, sizeof dot);
    if (t->e.issues.n > 0)
        dot[AIR_PROBLEMS] = t->e.issues.errors ? GW_ERR : t->e.issues.warnings ? GW_WARN : GW_DIM;
    nk_fill_rect(k->cv, r, 0.0f, GW_PANEL);
    nk_stroke_line(k->cv, r.x + 0.5f, r.y, r.x + 0.5f, r.y + r.h, 1.0f, GW_LINE);
    nk_stroke_line(k->cv, r.x, r.y + 37.5f, r.x + r.w, r.y + 37.5f, 1.0f, GW_LINE);
    i = edk_tabs(k, nk_rect(r.x + 4.0f, r.y, r.w - 8.0f, 38.0f), NAME, dot, AIR_PANELS, t->panel);
    if (i >= 0)
        t->panel = i;
    if (t->panel == AIR_PROBLEMS) {
        panel_problems(t, in);
        return;
    }
    if (edk_panel(k, ID[t->panel], in, &t->height[t->panel])) {
        if (t->panel == AIR_ONE)
            panel_one(t);
        else if (t->panel == AIR_MANY)
            panel_many(t);
        else
            panel_file(t);
        edk_panel_end(k);
    }
}

/* ---- how to begin ---------------------------------------------------------------------------------------- */

static void ask_open(void *ud, const char *path)
{
    if (path != NULL)
        sbw_open(((airtab *)ud)->w, path);
}

static void begin_new(void *ud)
{
    airtab *t = ud;
    sbx_air a;
    char code[8];
    gw_copy(code, sizeof code, t->new_code);
    doc_fresh(t);
    edd_made(&t->d);
    sbx_air_init(&a);
    gw_copy(a.airport, sizeof a.airport, code);
    aed_reset(&t->e, &a, 1); /* so far there is nothing to lose */
    begin_with(t);
    t->started = 1;
    t->fit = 1;
}

static void begin(airtab *t, struct nk_rect r)
{
    edk *k = &t->k;
    float w = 560.0f, x = (float)(int)(r.x + (r.w - w) / 2.0f), y = r.y + 40.0f;
    struct nk_rect b, q;
    int lib = edd_has_library(&t->d);
    const sbx_apt *a = sbw_apt(t->w, SBW_APT_EDITOR, NULL);
    a = a != NULL ? a : sbw_apt(t->w, SBW_APT_SESSION, NULL);
    if (!t->code_touched && a != NULL && strcmp(t->new_code, a->icao) != 0)
        gw_copy(t->new_code, sizeof t->new_code, a->icao);
    k->about = 0;
    gw_text(k->cv, x, y, "Begin with a scenario", k->f.f->title, GW_TEXT);
    y += 40.0f;
#define CARD(h, title, says)                                                                                                          \
    do {                                                                                                                              \
        b = nk_rect(x, y, w, (h));                                                                                                    \
        nk_fill_rect(k->cv, b, 8.0f, GW_CARD);                                                                                        \
        edk_label(k, nk_rect(b.x + 16.0f, b.y + 10.0f, 300.0f, 22.0f), (title), k->f.f->bold, GW_TEXT, 0);                            \
        edk_label(k, nk_rect(b.x + 16.0f, b.y + 32.0f, w - 32.0f, 18.0f), (says), k->f.f->small, GW_DIM, 0);                          \
        y += (h) + 12.0f;                                                                                                             \
    } while (0)
    CARD(92.0f, "A new one", "For which airport? Its stands and runways are the places aircraft can be put on.");
    if (edk_field(k, AF_NEW_CODE, nk_rect(b.x + 16.0f, b.y + 56.0f, 90.0f, 28.0f), t->new_code, "EIDW", 0))
        t->code_touched = 1;
    if (edk_button(k, nk_rect(b.x + 114.0f, b.y + 56.0f, 110.0f, 28.0f), "Begin", EDK_PRIMARY, 1, "An empty scenario")) {
        (void)edk_flush(k);
        edd_then(&t->d, begin_new);
    }
    CARD(92.0f, "A file", "openfsd's own (.scenario.json) or TWRTrainer's (.air). You can also drop it on this window.");
    if (edk_button(k, nk_rect(b.x + 16.0f, b.y + 56.0f, 130.0f, 28.0f), "Open a file", EDK_PLAIN, 1, "Open a scenario (Ctrl+O)")) {
        filebox_ask f;
        memset(&f, 0, sizeof f);
        f.title = "Open a scenario";
        f.what = "Scenarios";
        f.exts = SBW_EXT_SCENARIO;
        f.done = ask_open;
        f.ud = t;
        sbw_file(t->w, &f);
    }
    q = nk_rect(b.x + 154.0f, b.y + 56.0f, 160.0f, 28.0f);
    if (edk_drop_button(k, q, "From the server", EDK_PLAIN, lib,
                        lib ? "The scenarios in the server's library" : sbw_can_send(t->w) ? "The server has no scenarios yet" : "This window has no connection to a server"))
        edd_library(&t->d, q);
    CARD(92.0f, "What flies now", "The aircraft of the session this window has joined, as they are at this moment.");
    session_button(t, nk_rect(b.x + 16.0f, b.y + 56.0f, 200.0f, 28.0f));
#undef CARD
}

/* ---- the frame ----------------------------------------------------------------------------------------------- */

static int beginning(const airtab *t) { return !t->d.open || (aed_blank(&t->e) && !t->started); }

static void keys(airtab *t)
{
    edk *k = &t->k;
    if (!k->f.live)
        return;
    edd_keys(&t->d);
    if (beginning(t))
        return;
    air_table_left(t);
    if (k->ed || k->f.typing)
        return;
    air_keys(t);
}

static void frame(void *p, const sbw_frame *f)
{
    char grey[EDK_WHY];
    airtab *t = p;
    edk *k = &t->k;
    struct nk_rect a = f->area, bar = nk_rect(a.x, a.y, a.w, BAR), rest, left, q;
    float side = a.w < 1100.0f ? 300.0f : 330.0f, off, was = t->split;
    edk_begin(k, f);
    keys(t);
    if (t->e.rev != t->seen) {
        t->seen = t->e.rev;
        t->changed_at = f->now;
    }
    q = edd_bar(&t->d, bar, NULL, 0);
    if (!beginning(t)) {
        float x = q.x + q.w, y = a.y + 6.0f;
        x -= 132.0f;
        edd_use_button(&t->d, nk_rect(x, y, 126.0f, 28.0f), "Load into session");
        x -= 82.0f;
        if (edk_button(k, nk_rect(x, y, 76.0f, 28.0f), "Add many", t->panel == AIR_MANY ? EDK_ON : EDK_PLAIN, 1, "Departures, arrivals, circuits by the dozen"))
            t->panel = AIR_MANY;
        x -= 102.0f;
        if (edk_button(k, nk_rect(x, y, 96.0f, 28.0f), "New aircraft", EDK_PLAIN, 1, "One like this one, on the next free stand (Insert)"))
            air_do(t, AM_NEW, nk_rect(x, y, 96.0f, 28.0f));
    }
    off = edd_offer(&t->d, nk_rect(a.x, a.y + BAR, a.w, a.h - BAR));
    rest = nk_rect(a.x, a.y + BAR + off, a.w, a.h - BAR - off);
    if (beginning(t))
        begin(t, rest);
    else {
        float most;
        air_source(t);
        air_source_picked(t);
        panel(t, nk_rect(rest.x + rest.w - side, rest.y, side, rest.h));
        nk_push_scissor(k->cv, a);
        left = nk_rect(rest.x, rest.y, rest.w - side, rest.h);
        most = left.h - 150.0f;
        most = most < 140.0f ? 140.0f : most;
        t->split = t->split < 140.0f ? (float)(int)(left.h * 0.42f) : t->split;
        {
            float low = t->split < most ? t->split : most, at = left.y + left.h - low;
            struct nk_rect g = nk_rect(left.x, at - GRAB_H, left.w, GRAB_H);
            float pos = at;
            int s;
            air_map(t, nk_rect(left.x, left.y, left.w, left.h - low - GRAB_H));
            nk_push_scissor(k->cv, a);
            air_low(t, nk_rect(left.x, at, left.w, low));
            nk_push_scissor(k->cv, a);
            nk_fill_rect(k->cv, g, 0.0f, GW_PANEL);
            nk_stroke_line(k->cv, g.x, g.y + 0.5f, g.x + g.w, g.y + 0.5f, 1.0f, GW_LINE);
            s = edk_split(k, AO_SPLIT, g, 1, &pos, left.y + left.h - most, left.y + left.h - 140.0f);
            if (s != 0 && pos != at)
                t->split = left.y + left.h - pos;
            if (s < 0 || (s == 0 && was != t->split && was > 0.0f)) {
                char z[24];
                number(z, sizeof z, t->split, 0);
                sbw_conf_set(t->w, "air.split", z);
            }
        }
        if ((t->e.checked != t->e.rev || t->e.checked_gen != t->e.apt_gen) && t->e.drag == AED_D_NONE && !t->chip && f->now - t->changed_at >= CHECK_S) {
            aed_check(&t->e);
            k->again = 1;
        }
    }
    edd_poll(&t->d, t->e.drag != AED_D_NONE || t->chip != 0);
    edk_end(k);
    if (edk_grey(k, grey)[0])
        sbw_say(t->w, SBW_NOTE, grey);
}

static double next(void *p, double now)
{
    airtab *t = p;
    double a = edk_next(&t->k, now), b = edd_next(&t->d), c = -1.0;
    if (t->d.open && (t->e.checked != t->e.rev || t->e.checked_gen != t->e.apt_gen))
        c = t->changed_at + CHECK_S;
    a = a < 0.0 || (b >= 0.0 && b < a) ? b : a;
    return a < 0.0 || (c >= 0.0 && c < a) ? c : a;
}

static void *open_tab(sbw *w)
{
    airtab *t = calloc(1, sizeof *t);
    int v = 0;
    if (t == NULL)
        return NULL;
    t->w = w;
    t->c = sbc_new();
    if (t->c == NULL || edk_init(&t->k, apply, t) != 0) {
        sbc_free(t->c);
        free(t);
        return NULL;
    }
    aed_init(&t->e);
    t->show = SBC_SHOW_ALL;
    t->back_col = t->over = -1;
    t->problems.fix = fix_label;
    t->problems.ud = t;
    t->problems.none = "Nothing is wrong with it.";
    t->low = strcmp(sbw_conf(w, "air.low"), "times") == 0 ? AIR_TIMES : AIR_TABLE;
    if (slice_to_int(slice_cstr(sbw_conf(w, "air.split")), 140, 4000, &v) == 0)
        t->split = (float)v;
    air_columns_load(t);
    edd_init(&t->d, w, &t->k, &OPS, t);
    return t;
}

static void close_tab(void *p)
{
    airtab *t = p;
    edd_free(&t->d);
    edk_free(&t->k);
    if (t->have_made)
        sbx_air_free(&t->made);
    aed_free(&t->e);
    sbc_free(t->c);
    free(t->lane);
    free(t);
}

const aed *sbx_air_model(const void *t) { return &((const airtab *)t)->e; }
const edk *sbx_air_kit(const void *t) { return &((const airtab *)t)->k; }
const sbc *sbx_air_map(const void *t) { return ((const airtab *)t)->c; }

static int file(void *p, const char *path, const char *name, slice text) { return edd_file(&((airtab *)p)->d, path, name, text); }
static int unsaved(void *p, char *name, size_t cap) { return edd_unsaved(&((airtab *)p)->d, name, cap); }
static int save(void *p)
{
    int rc = edd_save_to_close(&((airtab *)p)->d);
    ((airtab *)p)->d.asked_save = rc == 1;
    return rc;
}
static int waits(void *p) { return edd_waits(&((airtab *)p)->d); }
static void poll(void *p) { edd_transfers(&((airtab *)p)->d); }

static const char *const HELP[] = {"Type", "Change the cell, or begin a new aircraft in the last row", "Enter", "Change it; again: down to the next",
                                   "Tab", "The next cell to the right", "Shift+Down", "Choose several rows", "Ctrl+D", "Fill down, or duplicate one aircraft",
                                   "Ctrl+Enter", "What is typed, for all chosen rows", "Insert", "A new aircraft like this one",
                                   "Ctrl+C, X, V", "Copy, cut, paste rows, also from other programs", "Del", "Empty the cell, or delete the chosen rows",
                                   "Ctrl+F", "Find", "Ctrl+Z", "Undo, with Shift do again", "Ctrl+S", "Save, with Shift under a new name",
                                   "Double-click", "On the map: a new aircraft there", "Ctrl+drag", "Put it anywhere, without a stand or final catching it", NULL};

const sbw_tab sbx_tab_scenario = {"Scenario", open_tab, close_tab, frame, next, unsaved, save, file, HELP, poll, waits};
