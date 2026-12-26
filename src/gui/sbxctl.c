/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab without a window: see sbxctl.h. */
#include "gui/sbxctl.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "gui/model.h"
#include "sweatbox/native.h"
#include "sweatbox/sim.h"
#include "sweatbox/types.h"
#include "text/gui.h"

static char low(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

static void copy(char *dst, size_t cap, const char *src)
{
    gm_str s;
    gm_str_init(&s, dst, cap);
    gm_str_puts(&s, src);
}

/* ---- the list ------------------------------------------------------------------------- */

int sct_waits(const v2_sbx_aircraft *a)
{
    switch (a->st) {
    case SBX_ST_HOLD_SHORT:
    case SBX_ST_POSITION: return a->cleared_takeoff ? 0 : 2;
    case SBX_ST_CLEAR: return 2;
    case SBX_ST_STOPPED: return 2;
    case SBX_ST_HOLD:
    case SBX_ST_FOLLOW: return 1;
    default: return 0;
    }
}

/* Is the word (lower case, n bytes) somewhere in z? */
static int has(const char *z, const char *word, size_t n)
{
    size_t i;
    for (; *z != '\0'; z++) {
        for (i = 0; i < n && low(z[i]) == low(word[i]); i++) {}
        if (i == n)
            return 1;
    }
    return 0;
}

int sct_match(const v2_sbx_aircraft *a, const char *f)
{
    char sq[8];
    gm_str s;
    gm_str_init(&s, sq, sizeof sq);
    gm_str_zpad(&s, a->squawk, 4);
    for (;;) {
        size_t n;
        while (*f == ' ')
            f++;
        n = strcspn(f, " ");
        if (n == 0)
            return 1;
        if (n >= 4u && has("waiting", f, n)) { /* for whoever asks, not behind another aircraft */
            if (sct_waits(a) != 2)
                return 0;
        } else if (!has(a->callsign, f, n) && !has(a->type, f, n) && !has(a->status, f, n) && !has(a->todo, f, n) && !has(sq, f, n) &&
            !has(a->rules == 'I' ? "ifr" : "vfr", f, n) && !has(a->on_ground ? "ground" : "air", f, n) &&
            !has(a->dep, f, n) && !has(a->arr, f, n))
            return 0;
        f += n;
    }
}

int sct_list_find(const sct_list *l, uint64_t id)
{
    size_t i;
    for (i = 0; i < l->n; i++)
        if (l->row[i].ac.session == id)
            return (int)i;
    return -1;
}

/* qsort has no context: what is compared is put beside each row first. */
typedef struct {
    int by, down;
    double num;
    const char *text;
    const sct_row *r;
} sortkey;

static int text_cmp(const char *a, const char *b)
{
    while (*a != '\0' && low(*a) == low(*b))
        a++, b++;
    return (int)(unsigned char)low(*a) - (int)(unsigned char)low(*b);
}

static int key_cmp(const void *x, const void *y)
{
    const sortkey *a = x, *b = y;
    int c = a->text != NULL ? text_cmp(a->text, b->text) : a->num < b->num ? -1 : a->num > b->num;
    if (a->text != NULL && c != 0 && (a->text[0] == '\0' || b->text[0] == '\0'))
        return a->text[0] == '\0' ? 1 : -1; /* nothing to say is last either way */
    if (a->down)
        c = -c;
    return c != 0 ? c : text_cmp(a->r->ac.callsign, b->r->ac.callsign);
}

static void sort_key(sortkey *k, const sct_row *r, int by, int down)
{
    const v2_sbx_aircraft *a = &r->ac;
    memset(k, 0, sizeof *k);
    k->by = by;
    k->down = down;
    k->r = r;
    switch (by) {
    case SCT_BY_TYPE: k->text = a->type; break;
    case SCT_BY_RULES: k->num = a->rules; break;
    case SCT_BY_STATUS: k->text = a->status; break;
    case SCT_BY_TODO: k->text = a->todo; break;
    case SCT_BY_ALT: k->num = a->alt_ft; break;
    case SCT_BY_SPEED: k->num = a->gs_kt; break;
    case SCT_BY_HEADING: k->num = a->hdg; break;
    case SCT_BY_SQUAWK: k->num = a->squawk; break;
    case SCT_BY_WAITS: k->num = -sct_waits(a); break;
    default: k->text = a->callsign; break;
    }
}

static int sort_rows(sct_list *l)
{
    sortkey *k = malloc((l->n + 1u) * sizeof *k);
    sct_row *r = malloc((l->n + 1u) * sizeof *r);
    size_t i;
    if (k == NULL || r == NULL) {
        free(k);
        free(r);
        return -1;
    }
    for (i = 0; i < l->n; i++)
        sort_key(&k[i], &l->row[i], l->by, l->down);
    qsort(k, l->n, sizeof *k, key_cmp);
    for (i = 0; i < l->n; i++)
        r[i] = *k[i].r;
    free(k);
    free(l->row);
    l->row = r;
    l->cap = l->n + 1u;
    return 0;
}

static int add_row(sct_list *l, const v2_sbx_aircraft *a)
{
    if (l->n == l->cap) {
        size_t cap = l->cap ? 2u * l->cap : 32u;
        sct_row *r = realloc(l->row, cap * sizeof *r);
        if (r == NULL)
            return -1;
        l->row = r;
        l->cap = cap;
    }
    memset(&l->row[l->n], 0, sizeof l->row[0]);
    l->row[l->n++].ac = *a;
    return 0;
}

int sct_list_update(sct_list *l, const v2_sbx_aircraft *ac, size_t n, int held)
{
    size_t i, k;
    int changed = l->by != l->was_by || l->down != l->was_down || strcmp(l->filter, l->was_filter) != 0;
    l->was_by = l->by;
    l->was_down = l->down;
    copy(l->was_filter, sizeof l->was_filter, l->filter);
    if (!held || changed) {
        l->n = 0;
        for (i = 0; i < n; i++)
            if (sct_match(&ac[i], l->filter) && add_row(l, &ac[i]) != 0)
                return -1;
        return sort_rows(l);
    }
    for (i = 0; i < l->n; i++)
        l->row[i].gone = 1;
    for (i = 0; i < n; i++) {
        int in = sct_match(&ac[i], l->filter);
        /* they mostly are where they were */
        k = i < l->n && l->row[i].ac.session == ac[i].session ? i : (size_t)sct_list_find(l, ac[i].session);
        if (k < l->n) {
            l->row[k].ac = ac[i];
            l->row[k].gone = 0;
            l->row[k].out = !in;
        } else if (in && add_row(l, &ac[i]) != 0)
            return -1;
    }
    return 0;
}

void sct_list_free(sct_list *l)
{
    free(l->row);
    memset(l, 0, sizeof *l);
}

/* ---- what can be done with an aircraft now ------------------------------------------------ */

typedef struct {
    sct_action *v;
    size_t n, cap;
} acts;

static void act(acts *o, int kind, const char *label, const char *line)
{
    if (o->n == o->cap)
        return;
    copy(o->v[o->n].label, sizeof o->v[0].label, label);
    copy(o->v[o->n].line, sizeof o->v[0].line, line);
    o->v[o->n++].kind = kind;
}

/* fmt: the label, which may name the runway (or taxiway) `what`. */
static void act_of(acts *o, int kind, const char *cmd, const char *what, const char *fmt, ...) TEXT_PRINTF(5, 6);
static void act_of(acts *o, int kind, const char *cmd, const char *what, const char *fmt, ...)
{
    char l[sizeof o->v[0].label], z[40];
    va_list ap;
    gm_str s;
    va_start(ap, fmt);
    (void)text_vsnprintf(l, sizeof l, fmt, ap);
    va_end(ap);
    gm_str_init(&s, z, sizeof z);
    gm_str_puts(&s, cmd);
    gm_str_putc(&s, ' ');
    for (; *what; what++)
        gm_str_putc(&s, low(*what));
    act(o, kind, l, z);
}

int sct_flies(const v2_sbx_aircraft *a)
{
    return !a->on_ground && a->st != SBX_ST_LANDING;
}

static void departures(acts *o, const v2_sbx_aircraft *a, int first)
{
    int go = a->cleared_takeoff;
    act(o, go ? SCT_ON : first ? SCT_FIRST : SCT_PLAIN, T(gui_sweatbox_action_take_off), "cto");
    act(o, SCT_ASK, T(gui_sweatbox_action_take_off_heading), "cto ");
    act(o, go && a->traffic < 0 ? SCT_ON : SCT_PLAIN, T(gui_sweatbox_action_take_off_left), "ctomlt");
    act(o, go && a->traffic > 0 ? SCT_ON : SCT_PLAIN, T(gui_sweatbox_action_take_off_right), "ctomrt");
    if (go)
        act(o, SCT_PLAIN, T(gui_sweatbox_action_cancel_takeoff), "ctoc");
}

static void rounds(acts *o)
{
    act(o, SCT_PLAIN, T(gui_sweatbox_action_left_360), "ml3");
    act(o, SCT_PLAIN, T(gui_sweatbox_action_right_360), "mr3");
}

static void joins(acts *o, const char *rw)
{
    if (rw[0] == '\0')
        return;
    act_of(o, SCT_PLAIN, "app", rw, T(gui_sweatbox_action_join_approach), rw);
    act_of(o, SCT_PLAIN, "ef", rw, T(gui_sweatbox_action_join_final), rw);
    act_of(o, SCT_PLAIN, "eld", rw, "%s", T(gui_sweatbox_action_join_left_downwind));
    act_of(o, SCT_PLAIN, "erd", rw, "%s", T(gui_sweatbox_action_join_right_downwind));
    act_of(o, SCT_PLAIN, "elb", rw, "%s", T(gui_sweatbox_action_join_left_base));
    act_of(o, SCT_PLAIN, "erb", rw, "%s", T(gui_sweatbox_action_join_right_base));
    act_of(o, SCT_PLAIN, "elc", rw, "%s", T(gui_sweatbox_action_join_left_crosswind));
    act_of(o, SCT_PLAIN, "erc", rw, "%s", T(gui_sweatbox_action_join_right_crosswind));
}

size_t sct_actions(const v2_sbx_aircraft *a, const char *rw, sct_action *out, size_t cap)
{
    acts o;
    int dep;
    o.v = out;
    o.n = 0;
    o.cap = cap;
    dep = a->runway[0] != '\0';
    switch (a->st) {
    case SBX_ST_PARKED:
        if (a->helo) {
            act(&o, SCT_FIRST, T(gui_sweatbox_action_take_off_here), "ctopp");
            act(&o, SCT_ASK, T(gui_sweatbox_action_take_off_heading), "ctopp ");
        }
        act(&o, a->helo ? SCT_ASK : SCT_FIRST, T(gui_sweatbox_action_taxi), "taxi ");
        if (!a->helo)
            act(&o, SCT_ASK, T(gui_sweatbox_action_push), "push ");
        break;
    case SBX_ST_TAXI:
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_hold), "hold");
        act(&o, SCT_ASK, T(gui_sweatbox_action_taxi_other), "taxi ");
        act(&o, SCT_ASK, T(gui_sweatbox_action_cross), "cross ");
        if (dep) {
            act(&o, SCT_PLAIN, T(gui_sweatbox_action_line_up), "pos");
            departures(&o, a, 0);
        }
        break;
    case SBX_ST_HOLD:
        act(&o, SCT_FIRST, T(gui_sweatbox_action_go_on), "res");
        act(&o, SCT_ASK, T(gui_sweatbox_action_taxi_other), "taxi ");
        act(&o, SCT_ASK, T(gui_sweatbox_action_push), "push ");
        break;
    case SBX_ST_FOLLOW:
        act(&o, SCT_FIRST, T(gui_sweatbox_action_pass), "pass");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_hold), "hold");
        act(&o, SCT_ASK, T(gui_sweatbox_action_taxi_other), "taxi ");
        act(&o, SCT_ASK, T(gui_sweatbox_action_push), "push ");
        break;
    case SBX_ST_HOLD_SHORT:
        if (a->hold_short[0] != '\0' && text_cmp(a->hold_short, a->runway) == 0) {
            act(&o, SCT_FIRST, T(gui_sweatbox_action_line_up), "pos");
            departures(&o, a, 1);
        } else {
            if (a->hold_short[0] != '\0')
                act_of(&o, SCT_FIRST, "cross", a->hold_short, T(gui_sweatbox_action_cross_runway), a->hold_short);
            act(&o, SCT_PLAIN, T(gui_sweatbox_action_go_on), "res");
        }
        act(&o, SCT_ASK, T(gui_sweatbox_action_taxi_other), "taxi ");
        break;
    case SBX_ST_POSITION:
        departures(&o, a, 1);
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_back_to_hold), "hs");
        act(&o, SCT_ASK, T(gui_sweatbox_action_taxi), "taxi ");
        break;
    case SBX_ST_TAKEOFF:
    case SBX_ST_DEPARTING:
    case SBX_ST_UPWIND:
        if (a->st == SBX_ST_TAKEOFF)
            act(&o, SCT_PLAIN, T(gui_sweatbox_action_cancel_takeoff), "ctoc");
        else if (a->traffic != 0 || a->st == SBX_ST_UPWIND)
            act(&o, SCT_FIRST, T(gui_sweatbox_action_turn_crosswind), "tc");
        act(&o, a->traffic < 0 ? SCT_ON : SCT_PLAIN, T(gui_sweatbox_action_left_traffic), "mlt");
        act(&o, a->traffic > 0 ? SCT_ON : SCT_PLAIN, T(gui_sweatbox_action_right_traffic), "mrt");
        if (a->st != SBX_ST_TAKEOFF) {
            act(&o, SCT_PLAIN, T(gui_sweatbox_action_extend_upwind), "ext");
            act(&o, SCT_PLAIN, T(gui_sweatbox_action_present_heading), "fph");
            act(&o, SCT_ASK, T(gui_sweatbox_action_direct), "dct ");
        }
        break;
    case SBX_ST_CROSSWIND:
        act(&o, SCT_FIRST, T(gui_sweatbox_action_turn_downwind), "td");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_extend_crosswind), "ext");
        rounds(&o);
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_turn_270), "m2");
        break;
    case SBX_ST_DOWNWIND:
        act(&o, SCT_FIRST, T(gui_sweatbox_action_turn_base), "tb");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_extend_downwind), "ext");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_short_approach), "msa");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_turn_270), "m2");
        rounds(&o);
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_normal_approach), "mna");
        act(&o, SCT_ASK, T(gui_sweatbox_action_pattern_size), "ps ");
        break;
    case SBX_ST_BASE:
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_go_around), "ga");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_short_approach), "msa");
        rounds(&o);
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_turn_270), "m2");
        act(&o, SCT_ASK, T(gui_sweatbox_action_land_hold_short), "lahso ");
        break;
    case SBX_ST_FINAL:
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_go_around), "ga");
        act(&o, SCT_ASK, T(gui_sweatbox_action_land_hold_short), "lahso ");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_s_turns_left), "mls");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_s_turns_right), "mrs");
        rounds(&o);
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_exit_left), "el");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_exit_right), "er");
        break;
    case SBX_ST_LANDING:
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_exit_left), "el");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_exit_right), "er");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_go_around), "ga");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_no_stop), "nostop");
        act(&o, SCT_ASK, T(gui_sweatbox_action_then_taxi), "taxi ");
        break;
    case SBX_ST_STOPPED:
        act(&o, SCT_FIRST, T(gui_sweatbox_action_go), "go");
        act(&o, SCT_ASK, T(gui_sweatbox_action_taxi), "taxi ");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_exit_left), "el");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_exit_right), "er");
        break;
    case SBX_ST_CLEARING:
        act(&o, SCT_ASK, T(gui_sweatbox_action_then_taxi), "taxi ");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_no_stop), "nostop");
        break;
    case SBX_ST_CLEAR: act(&o, SCT_FIRST, T(gui_sweatbox_action_taxi), "taxi "); break;
    case SBX_ST_FLYING:
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_present_heading), "fph");
        act(&o, SCT_ASK, T(gui_sweatbox_action_direct), "dct ");
        joins(&o, rw);
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_circle_left), "orbit l");
        act(&o, SCT_PLAIN, T(gui_sweatbox_action_circle_right), "orbit r");
        if (a->helo)
            act(&o, SCT_PLAIN, T(gui_sweatbox_action_land_here), "land");
        break;
    default: break;
    }
    return o.n;
}

size_t sct_landings(const v2_sbx_aircraft *a, sct_action out[4])
{
    static const struct {
        text_ref label;
        const char *line;
        int kind;
    } L[4] = {{TR(gui_sweatbox_action_full_stop), "fs", SBX_LAND_FULL_STOP}, {TR(gui_sweatbox_action_touch_and_go), "tg", SBX_LAND_TOUCH_GO},
              {TR(gui_sweatbox_action_stop_and_go), "sg", SBX_LAND_STOP_GO}, {TR(gui_sweatbox_action_low_approach), "la", SBX_LAND_LOW_APP}};
    acts o;
    int i;
    switch (a->st) {
    case SBX_ST_DEPARTING:
        if (a->traffic == 0)
            return 0;
        break;
    case SBX_ST_UPWIND:
    case SBX_ST_CROSSWIND:
    case SBX_ST_DOWNWIND:
    case SBX_ST_BASE:
    case SBX_ST_FINAL: break;
    default: return 0;
    }
    o.v = out;
    o.n = 0;
    o.cap = 4;
    for (i = 0; i < 4; i++)
        act(&o, a->landing == L[i].kind ? SCT_ON : SCT_PLAIN, text_get(text_lang_now, L[i].label), L[i].line);
    return o.n;
}

/* ---- a command line ------------------------------------------------------------------------ */

static int blank(char c) { return c == ' ' || c == '\t'; }

/* Does the word (n bytes) begin z, in any case? */
static int begins(const char *z, const char *word, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (z[i] == '\0' || low(z[i]) != low(word[i]))
            return 0;
    return 1;
}

static int same(const char *z, const char *word, size_t n) { return begins(z, word, n) && z[n] == '\0'; }

static void offer(sct_hint *h, const char *text, const char *tail, const char *note)
{
    gm_str s;
    size_t i;
    for (i = 0; i < h->n; i++) { /* two parts of a taxiway are one name */
        size_t n = strlen(text);
        if (begins(h->v[i].text, text, n) && strcmp(h->v[i].text + n, tail) == 0)
            return;
    }
    if (h->n == SCT_OFFERS) {
        h->more++;
        return;
    }
    gm_str_init(&s, h->v[h->n].text, sizeof h->v[0].text);
    gm_str_puts(&s, text);
    gm_str_puts(&s, tail);
    copy(h->v[h->n++].note, sizeof h->v[0].note, note);
}

static void offer_command(sct_hint *h, const sbx_cmd *c, const char *alias, const char *tail)
{
    char note[sizeof h->v[0].note], name[32];
    gm_str s;
    gm_str_init(&s, note, sizeof note);
    if (alias != NULL) {
        gm_str_fmt(&s, T(gui_sweatbox_offer_alias), c->name);
        gm_str_putc(&s, ' ');
    } else if (c->params[0]) {
        gm_str_puts(&s, strlen(c->params) < 40u ? c->params : "...");
        gm_str_puts(&s, "  ");
    }
    gm_str_puts(&s, sbx_cmd_what(c, text_lang_now));
    if (alias != NULL) {
        gm_str_init(&s, name, sizeof name);
        gm_str_putn(&s, alias, strcspn(alias, " "));
    }
    offer(h, alias != NULL ? name : c->name, c->params[0] ? tail : "", note);
}

static void offer_commands(sct_hint *h, const char *word, size_t n, const char *tail)
{
    size_t i;
    int pass;
    for (pass = 0; pass < 3; pass++) /* what was typed exactly, those that begin with it, other names for one */
        for (i = 0; i < sbx_cmd_count(); i++) {
            const sbx_cmd *c = sbx_cmd_at(i);
            const char *a;
            if ((c->flags & SBX_C_HIDDEN) || (n == 0 && c->group == SBX_G_DEBUG))
                continue;
            if (pass < 2 && begins(c->name, word, n) && (c->name[n] == '\0') == (pass == 0))
                offer_command(h, c, NULL, tail);
            for (a = c->aliases; pass == 2 && n > 0 && *a != '\0'; a += strcspn(a, " "), a += *a == ' ')
                if (begins(a, word, n) && !begins(c->name, word, n))
                    offer_command(h, c, a, tail);
        }
}

static void offer_callsigns(sct_hint *h, const sct_names *x, const char *word, size_t n, const char *tail)
{
    size_t i;
    for (i = 0; x->v != NULL && i < x->v->nac; i++)
        if (begins(x->v->ac[i].callsign, word, n))
            offer(h, x->v->ac[i].callsign, tail, x->v->ac[i].status);
}

static int stand_taken(const sct_names *x, const char *name)
{
    size_t i;
    for (i = 0; x->v != NULL && i < x->v->nac; i++)
        if (x->v->ac[i].on_ground && text_cmp(x->v->ac[i].on, name) == 0)
            return 1;
    return 0;
}

static void lower(const char *z, char *out, size_t cap)
{
    size_t i;
    for (i = 0; z[i] != '\0' && i + 1u < cap; i++)
        out[i] = low(z[i]);
    out[i] = '\0';
}

/* Names of the airport's surfaces of these kinds (bits by sbx_kind) that begin with the word. */
static void offer_surfaces(sct_hint *h, const sct_names *x, unsigned kinds, const char *word, size_t n)
{
    size_t i;
    int e, k;
    static const int order[] = {SBX_TAXIWAY, SBX_RUNWAY, SBX_HOLD, SBX_PARKING};
    for (k = 0; k < 4 && x->apt != NULL; k++)
        for (i = 0; i < x->apt->ns; i++) {
            const sbx_surface *s = &x->apt->s[i];
            char z[SBX_NAME_MAX + 2];
            if ((int)s->kind != order[k] || !(kinds & (1u << s->kind)))
                continue;
            for (e = 0; e < (s->kind == SBX_RUNWAY ? 2 : 1); e++) {
                if (s->kind == SBX_PARKING) {
                    z[0] = '@';
                    lower(s->name, z + 1, sizeof z - 1u);
                } else
                    lower(e ? s->name2 : s->name, z, sizeof z);
                if (z[0] != '\0' && begins(z, word, n))
                    offer(h, z, " ",
                          s->kind == SBX_RUNWAY ? T(gui_sweatbox_offer_runway) : s->kind == SBX_TAXIWAY ? T(gui_sweatbox_offer_taxiway)
                          : s->kind == SBX_HOLD ? T(gui_sweatbox_offer_hold) : stand_taken(x, s->name) ? T(gui_sweatbox_offer_stand_taken)
                          : T(gui_sweatbox_offer_stand_free));
            }
        }
}

static void offer_files(sct_hint *h, const sct_names *x, int kind, const char *word, size_t n)
{
    size_t i;
    for (i = 0; x->v != NULL && i < x->v->nfiles; i++)
        if (x->v->files[i].kind == kind && begins(x->v->files[i].name, word, n))
            offer(h, x->v->files[i].name, "", x->v->files[i].icao);
}

/* The parameters of a command as its table writes them: words, of which
 * brackets and bars say how they are used. The n'th of them. */
static int param(const char *p, size_t n, size_t *from, size_t *to)
{
    size_t i = 0;
    for (;; n--) {
        while (p[i] == ' ' || p[i] == '[' || p[i] == ']')
            i++;
        if (p[i] == '\0')
            return 0;
        *from = i;
        while (p[i] != '\0' && p[i] != ' ' && p[i] != ']')
            i++;
        *to = i;
        if (n == 0)
            return 1;
    }
}

/* Is it typed as it is (lower case)? "hs" of "PATH [hs POINTS]", but not a choice. */
static int literal(const char *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i] < 'a' || p[i] > 'z')
            return 0;
    return n > 0;
}

/* A value that goes on over several words. */
static int is_long(const char *p, size_t n)
{
    static const char *const W[] = {"PATH", "POINTS", "TEXT", "ROUTE", "NAME", "COMMAND"};
    size_t i;
    for (i = 0; i < sizeof W / sizeof W[0]; i++)
        if (strlen(W[i]) == n && memcmp(W[i], p, n) == 0)
            return 1;
    return 0;
}

static int part_is(const char *p, size_t n, const char *z) { return strlen(z) == n && memcmp(z, p, n) == 0; }

/* The offers for one of the words of a parameter: `RUNWAY`, `on`, `@STAND`. */
static void offer_value(sct_hint *h, const sct_names *x, const sbx_cmd *c, const char *p, size_t pn, const char *word, size_t n,
                        const char *first, size_t nfirst)
{
    char z[24];
    if (literal(p, pn)) {
        gm_str s;
        gm_str_init(&s, z, sizeof z);
        gm_str_putn(&s, p, pn);
        if (begins(z, word, n))
            offer(h, z, " ", "");
    } else if (part_is(p, pn, "RUNWAY"))
        offer_surfaces(h, x, 1u << SBX_RUNWAY, word, n);
    else if (part_is(p, pn, "TAXIWAY"))
        offer_surfaces(h, x, 1u << SBX_TAXIWAY, word, n);
    else if (part_is(p, pn, "HOLD"))
        offer_surfaces(h, x, 1u << SBX_HOLD, word, n);
    else if (part_is(p, pn, "@STAND")) {
        if (n > 0 && word[0] == '@')
            offer_surfaces(h, x, 1u << SBX_PARKING, word, n);
        else if (n == 0)
            offer(h, "@", "", T(gui_sweatbox_offer_stand));
    } else if (part_is(p, pn, "PATH")) {
        offer_surfaces(h, x, n > 0 && word[0] == '@' ? 1u << SBX_PARKING : 1u << SBX_TAXIWAY | 1u << SBX_RUNWAY, word, n);
    } else if (part_is(p, pn, "POINTS"))
        offer_surfaces(h, x, 1u << SBX_RUNWAY | 1u << SBX_TAXIWAY | 1u << SBX_HOLD, word, n);
    else if (part_is(p, pn, "NAME")) {
        int kind = same("airport", c->name, strlen(c->name)) ? V2_SBX_F_AIRPORT : same("scenario", c->name, strlen(c->name)) ? V2_SBX_F_SCENARIO
                   : same("resume", c->name, strlen(c->name)) ? V2_SBX_F_SAVED : 0;
        size_t i;
        if (same("rm", c->name, strlen(c->name)))
            kind = same("airport", first, nfirst) ? V2_SBX_F_AIRPORT : same("scenario", first, nfirst) ? V2_SBX_F_SCENARIO : V2_SBX_F_SAVED;
        if (kind != 0)
            offer_files(h, x, kind, word, n);
        for (i = 0; same("join", c->name, strlen(c->name)) && x->v != NULL && i < x->v->nsessions; i++)
            if (begins(x->v->sessions[i].name, word, n))
                offer(h, x->v->sessions[i].name, "", x->v->sessions[i].icao);
    } else if (part_is(p, pn, "COMMAND") && !(c->flags & SBX_C_DESK))
        offer_commands(h, word, n, " ");
    else if (part_is(p, pn, "COMMAND"))
        offer_commands(h, word, n, "");
}

/* `add` says where in three ways: a runway and miles, a stand, or a bearing,
 * miles and an altitude. Which of its parameters word `at` is, by the fourth. */
static size_t add_param(const char *const *w, size_t at)
{
    enum { MILES = 4, MILES_OUT, ALTITUDE, TYPE };
    if (at <= 3u)
        return at;
    if (w[3][0] == '@')
        return TYPE;
    if (w[3][0] == '-')
        return at == 4u ? MILES_OUT : at == 5u ? ALTITUDE : TYPE;
    return at == 4u ? MILES : TYPE;
}

void sct_complete(const char *line, size_t cursor, const sct_names *x, sct_hint *h)
{
    const char *word[64], *p = line, *q;
    char cs[16], cmd[V2_SBX_LINE_MAX + 1];
    size_t len[64], nw = 0, i, k, n, from, to, pi, wi;
    int inside = 0;
    memset(h, 0, sizeof *h);
    n = strlen(line);
    cursor = cursor > n ? n : cursor;
    /* the command the cursor is in */
    for (q = p; (q = sbx_cmd_split(q, cmd, sizeof cmd)) != NULL && (size_t)(q - line) <= cursor;)
        p = q;
    while (blank(*p) && (size_t)(p - line) < cursor)
        p++;
    if (sbx_cmd_address(p, cs, sizeof cs, &q) && (size_t)(q - line) <= cursor) {
        p = q;
        inside = 1;
    }
    for (;;) { /* and what is behind `in 30` is one too */
        nw = 0;
        for (i = (size_t)(p - line); i < cursor && nw < 63u;) {
            while (i < cursor && blank(line[i]))
                i++;
            if (i == cursor)
                break;
            word[nw] = line + i;
            while (i < cursor && !blank(line[i]))
                i++;
            len[nw] = (size_t)(line + i - word[nw]);
            nw++;
        }
        if (nw == 0 || cursor == 0 || blank(line[cursor - 1u])) { /* a new word begins at the cursor */
            word[nw] = line + cursor;
            len[nw++] = 0;
        }
        if (nw < 3u || !same("in", word[0], len[0]))
            break;
        p = word[2];
        inside = 1;
    }
    h->from = (size_t)(word[nw - 1u] - line);
    h->to = cursor;
    while (h->to < n && !blank(line[h->to]) && line[h->to] != ';' && line[h->to] != ',')
        h->to++;
    h->word = (size_t)(word[0] - line);
    if (nw == 1u) {
        size_t whole = h->to - h->from;
        offer_commands(h, word[0], len[0], " ");
        if (len[0] > 0 && !inside)
            offer_callsigns(h, x, word[0], len[0], ", ");
        h->cmd = sbx_cmd_find(word[0], whole);
        if (h->cmd != NULL && (h->cmd->flags & SBX_C_HIDDEN))
            h->cmd = NULL;
        return;
    }
    h->cmd = sbx_cmd_find(word[0], len[0]);
    if (h->cmd == NULL) {
        h->unknown = 1;
        return;
    }
    /* which parameter the cursor is at: the words before it use up those before that */
    pi = 0;
    if (same("add", h->cmd->name, strlen(h->cmd->name)))
        pi = add_param(word + 1, nw - 2u);
    else
        for (wi = 1; wi + 1u < nw && param(h->cmd->params, pi, &from, &to); wi++) {
            const char *t = h->cmd->params + from;
            size_t f2, t2;
            if (literal(t, to - from) || !is_long(t, to - from)) {
                pi++;
                continue;
            }
            /* over several words, until one that is typed as it is */
            for (k = pi + 1u; param(h->cmd->params, k, &f2, &t2); k++)
                if (literal(h->cmd->params + f2, t2 - f2) && t2 - f2 == len[wi] && begins(h->cmd->params + f2, word[wi], len[wi])) {
                    pi = k + 1u;
                    break;
                }
        }
    if (!param(h->cmd->params, pi, &from, &to))
        return;
    h->p0 = from;
    h->p1 = to;
    { /* NAME is all of the rest: what is there of it is one word */
        const char *w = word[nw - 1u];
        size_t wn = len[nw - 1u];
        if (part_is(h->cmd->params + from, to - from, "NAME") || (to - from > 5u && memcmp(h->cmd->params + to - 5, "|NAME", 5) == 0)) {
            size_t firstw = same("rm", h->cmd->name, strlen(h->cmd->name)) ? 2u : 1u;
            if (nw > firstw) {
                w = word[firstw];
                wn = (size_t)(line + cursor - w);
                h->from = (size_t)(w - line);
                h->to = n;
            }
        }
        if (pi == 3u && same("add", h->cmd->name, strlen(h->cmd->name)))
            offer_value(h, x, h->cmd, "@STAND", 6, w, wn, "", 0);
        while (from < to) { /* one or the other */
            size_t m = strcspn(h->cmd->params + from, "| ]");
            offer_value(h, x, h->cmd, h->cmd->params + from, m, w, wn, nw > 1u ? word[1] : "", nw > 1u ? len[1] : 0);
            from += m + 1u;
        }
        if (part_is(h->cmd->params + h->p0, h->p1 - h->p0, "PATH") && wn == 0)
            offer(h, "hs", " ", T(gui_sweatbox_offer_hold_short));
    }
}

size_t sct_take(char *line, size_t cap, const sct_hint *h, size_t i)
{
    size_t n = strlen(line), t;
    if (i >= h->n || h->from > h->to || h->to > n)
        return 0;
    t = strlen(h->v[i].text);
    if (n - (h->to - h->from) + t + 1u > cap)
        return 0;
    memmove(line + h->from + t, line + h->to, n - h->to + 1u);
    memcpy(line + h->from, h->v[i].text, t);
    if (h->from + t > 0 && line[h->from + t - 1u] == ' ' && line[h->from + t] == ' ') /* one blank is enough */
        memmove(line + h->from + t, line + h->from + t + 1u, strlen(line + h->from + t));
    return h->from + t;
}

int sct_for_aircraft(const char *cmd)
{
    size_t n = strcspn(cmd, " \t");
    const sbx_cmd *c = sbx_cmd_find(cmd, n);
    while (c != NULL && strcmp(c->name, "in") == 0) {
        cmd += n;
        cmd += strspn(cmd, " \t");
        cmd += strcspn(cmd, " \t");
        cmd += strspn(cmd, " \t");
        n = strcspn(cmd, " \t");
        c = sbx_cmd_find(cmd, n);
    }
    return c != NULL && (c->flags & SBX_C_AIRCRAFT) != 0;
}

int sct_next(const char **at, char to[16], char *cmd, size_t cap, char *err, size_t ecap)
{
    char one[V2_SBX_LINE_MAX + 1], cs[16];
    const char *rest;
    while (*at != NULL) {
        size_t n;
        const char *from = *at + strspn(*at, " \t");
        *at = sbx_cmd_split(*at, one, sizeof one);
        if (one[0] == '\0' && from[0] != '\0' && from[0] != ';') { /* it did not fit */
            copy(err, ecap, T(gui_sweatbox_line_too_long));
            return -1;
        }
        rest = one;
        if (sbx_cmd_address(one, cs, sizeof cs, &rest)) {
            copy(to, 16, cs);
            if (rest[0] == '\0')
                continue; /* only a name: it is for what follows */
        }
        if (rest[0] == '\0')
            continue;
        n = strlen(rest);
        if (n >= cap) {
            copy(err, ecap, T(gui_sweatbox_line_too_long));
            return -1;
        }
        memcpy(cmd, rest, n + 1u);
        if (sct_for_aircraft(cmd) && to[0] == '\0') {
            (void)text_snprintf(err, ecap, T(gui_sweatbox_line_for_aircraft), (int)strcspn(cmd, " "), cmd);
            return -1;
        }
        return 1;
    }
    return 0;
}

/* ---- names ----------------------------------------------------------------------------------- */

void sct_file_name(const char *path, char *out, size_t cap)
{
    static const char *const ext[] = {SBX_AIRPORT_EXT, SBX_SCENARIO_EXT, ".apt", ".air", ".json", NULL};
    const char *base = path;
    size_t n, i;
    int e;
    for (i = 0; path[i] != '\0'; i++)
        if (path[i] == '/' || path[i] == '\\')
            base = path + i + 1;
    n = strlen(base);
    for (e = 0; ext[e] != NULL; e++) {
        size_t m = strlen(ext[e]);
        if (n > m && same(ext[e], base + n - m, m)) {
            n -= m;
            break;
        }
    }
    n = n < cap ? n : cap - 1u;
    for (i = 0; i < n; i++) {
        char c = base[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || strchr("._-() ", c) != NULL;
        out[i] = ok && c != '\0' ? c : '-';
    }
    while (n > 0 && (out[n - 1u] == ' ' || out[n - 1u] == '.'))
        n--;
    for (i = 0; i < n && (out[i] == ' ' || out[i] == '.'); i++)
        out[i] = '-';
    out[n] = '\0';
    if (n == 0)
        copy(out, cap, "file");
}

void sct_rating(uint32_t r, char out[SCT_RATING])
{
    static const char *const names[] = {"OBS", "S1", "S2", "S3", "C1", "C2", "C3", "I1", "I2", "I3", "SUP", "ADM"};
    gm_str s;
    gm_str_init(&s, out, SCT_RATING);
    if (r >= 1u && r <= 12u) {
        gm_str_puts(&s, names[r - 1u]);
        gm_str_puts(&s, " (");
    }
    gm_str_zpad(&s, r, 1);
    if (r >= 1u && r <= 12u)
        gm_str_putc(&s, ')');
}
