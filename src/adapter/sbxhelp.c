/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Help with the sweatbox's commands (see sbxhelp.h). */
#include "adapter/sbxhelp.h"

#include <string.h>

#include "adapter/convert.h"
#include "core/buf.h"
#include "sweatbox/cmd.h"

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; }

/* The parts one after another, cut where dst ends. */
static void join(char *dst, size_t cap, const char *a, const char *b, const char *c)
{
    char t[1024];
    size_t i, n = 0;
    const char *p[3];
    p[0] = a;
    p[1] = b;
    p[2] = c;
    for (i = 0; i < 3u; i++)
        for (; p[i] != NULL && *p[i] != '\0' && n + 1u < sizeof t; p[i]++)
            t[n++] = *p[i];
    t[n] = '\0';
    conv_clean(dst, cap, t);
}

/* ---- the buttons ------------------------------------------------------------------- */

typedef struct {
    oa_sbx_action *out;
    size_t n;
    const oa_sbx_aircraft *ac;
} list;

/* The tip is the command's own help, so that a button teaches it. */
static void add(list *l, const char *label, const char *line, const char *arg)
{
    oa_sbx_action *a;
    const sbx_cmd *c = sbx_cmd_find(line, strcspn(line, " "));
    size_t n;
    if (l->n == SBXHELP_ACTIONS_MAX)
        return;
    a = &l->out[l->n++];
    memset(a, 0, sizeof *a);
    conv_clean(a->label, sizeof a->label, label);
    join(a->line, sizeof a->line, line, arg, NULL);
    n = strlen(a->line);
    a->more = n > 0 && a->line[n - 1u] == ' ';
    if (c != NULL)
        conv_clean(a->tip, sizeof a->tip, c->help);
}

static void ground(list *l)
{
    const oa_sbx_aircraft *ac = l->ac;
    int own = ac->runway[0] != '\0' && strcmp(ac->hold_short, ac->runway) == 0;
    char label[24];
    switch (ac->st) {
    case OA_SBX_ST_PARKED:
    case OA_SBX_ST_CLEAR:
        add(l, "Taxi\xe2\x80\xa6", "taxi ", NULL);
        break;
    case OA_SBX_ST_TAXI:
        add(l, "Hold position", "hold", NULL);
        add(l, "Taxi\xe2\x80\xa6", "taxi ", NULL);
        break;
    case OA_SBX_ST_FOLLOW:
        add(l, "Hold position", "hold", NULL);
        add(l, "Pass", "pass", NULL);
        add(l, "Taxi\xe2\x80\xa6", "taxi ", NULL);
        break;
    case OA_SBX_ST_HOLD:
        add(l, "Go on", "res", NULL);
        add(l, "Taxi\xe2\x80\xa6", "taxi ", NULL);
        break;
    case OA_SBX_ST_HOLD_SHORT:
        if (!own && ac->hold_short[0] != '\0') {
            join(label, sizeof label, "Cross ", ac->hold_short, NULL);
            add(l, label, "cross ", ac->hold_short);
        }
        if (!own)
            add(l, "Taxi\xe2\x80\xa6", "taxi ", NULL);
        break;
    case OA_SBX_ST_LANDING:
        add(l, "Exit left", "el", NULL);
        add(l, "Exit right", "er", NULL);
        add(l, "Taxi\xe2\x80\xa6", "taxi ", NULL);
        add(l, "Do not stop", "nostop", NULL);
        return;
    case OA_SBX_ST_STOPPED:
        add(l, "Go", "go", NULL);
        add(l, "Taxi\xe2\x80\xa6", "taxi ", NULL);
        return;
    case OA_SBX_ST_CLEARING:
        add(l, "Taxi\xe2\x80\xa6", "taxi ", NULL);
        add(l, "Do not stop", "nostop", NULL);
        return;
    default: break;
    }
    if (ac->st == OA_SBX_ST_POSITION) {
        add(l, "Take off", "cto", NULL);
        add(l, "Left traffic", "ctomlt", NULL);
        add(l, "Right traffic", "ctomrt", NULL);
        add(l, ac->cleared_takeoff ? "Cancel take-off" : "Hold short", ac->cleared_takeoff ? "ctoc" : "hs", NULL);
    } else if (ac->runway[0] != '\0' && ac->st != OA_SBX_ST_PARKED && ac->st != OA_SBX_ST_CLEAR) {
        if (ac->cleared_takeoff) {
            add(l, "Cancel take-off", "ctoc", NULL);
        } else {
            add(l, "Line up and wait", "pos", NULL);
            add(l, "Take off", "cto", NULL);
            add(l, "Left traffic", "ctomlt", NULL);
            add(l, "Right traffic", "ctomrt", NULL);
        }
    }
    if (ac->helo)
        add(l, "Take off from here", "ctopp", NULL);
}

/* What it does when it gets to the runway, but for what it was told already. */
static void landing(list *l)
{
    if (l->ac->landing != 0)
        add(l, "Full stop", "fs", NULL);
    if (l->ac->landing != 1)
        add(l, "Touch and go", "tg", NULL);
    if (l->ac->landing != 2)
        add(l, "Stop and go", "sg", NULL);
    if (l->ac->landing != 3)
        add(l, "Low approach", "la", NULL);
}

static void airborne(list *l)
{
    switch (l->ac->st) {
    case OA_SBX_ST_TAKEOFF:
        if (l->ac->on_ground)
            add(l, "Cancel take-off", "ctoc", NULL);
        add(l, "Left traffic", "mlt", NULL);
        add(l, "Right traffic", "mrt", NULL);
        return;
    case OA_SBX_ST_UPWIND:
        add(l, "Turn crosswind", "tc", NULL);
        add(l, "Extend", "ext", NULL);
        break;
    case OA_SBX_ST_CROSSWIND:
        add(l, "Turn downwind", "td", NULL);
        add(l, "Extend", "ext", NULL);
        break;
    case OA_SBX_ST_DOWNWIND:
        add(l, "Turn base", "tb", NULL);
        add(l, "Extend", "ext", NULL);
        add(l, "Short approach", "msa", NULL);
        break;
    case OA_SBX_ST_BASE:
        add(l, "Go around", "ga", NULL);
        break;
    case OA_SBX_ST_FINAL:
        add(l, "Go around", "ga", NULL);
        add(l, "S-turns", "mls", NULL);
        break;
    default: /* on its way */
        add(l, "Heading\xe2\x80\xa6", "fh ", NULL);
        add(l, "Altitude\xe2\x80\xa6", "cm ", NULL);
        add(l, "Speed\xe2\x80\xa6", "spd ", NULL);
        add(l, "Left downwind\xe2\x80\xa6", "eld ", NULL);
        add(l, "Right downwind\xe2\x80\xa6", "erd ", NULL);
        add(l, "Final\xe2\x80\xa6", "ef ", NULL);
        if (l->ac->helo)
            add(l, "Land here", "land", NULL);
        return;
    }
    landing(l);
}

size_t sbxhelp_actions(const oa_sbx_aircraft *ac, oa_sbx_action out[SBXHELP_ACTIONS_MAX])
{
    list l;
    l.out = out;
    l.n = 0;
    l.ac = ac;
    switch (ac->st) {
    case OA_SBX_ST_PARKED:
    case OA_SBX_ST_TAXI:
    case OA_SBX_ST_HOLD:
    case OA_SBX_ST_HOLD_SHORT:
    case OA_SBX_ST_FOLLOW:
    case OA_SBX_ST_POSITION:
    case OA_SBX_ST_LANDING:
    case OA_SBX_ST_STOPPED:
    case OA_SBX_ST_CLEARING:
    case OA_SBX_ST_CLEAR: ground(&l); break;
    default: airborne(&l); break; /* also a state of a newer server */
    }
    add(&l, "Delete", "del", NULL);
    out[l.n - 1u].danger = 1;
    return l.n;
}

/* ---- completion ------------------------------------------------------------------------ */

typedef struct {
    oa_sbx_completion *out;
    size_t n, cap;
    size_t at;                 /* of the word that is completed */
    const char *word;
    size_t len;
} found;

static int starts(const char *s, const char *word, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (s[i] == '\0' || lower(s[i]) != lower(word[i]))
            return 0;
    return 1;
}

static void offer(found *f, int kind, const char *text, const char *after, const char *h1, const char *h2,
                  const char *h3)
{
    oa_sbx_completion *c;
    size_t i;
    char t[sizeof c->text];
    join(t, sizeof t, text, after, NULL);
    for (i = 0; i < f->n; i++)
        if (strcmp(f->out[i].text, t) == 0)
            return;
    if (f->n == f->cap)
        return;
    c = &f->out[f->n++];
    memset(c, 0, sizeof *c);
    c->at = (uint32_t)f->at;
    c->kind = kind;
    memcpy(c->text, t, sizeof t);
    join(c->hint, sizeof c->hint, h1, h2, h3);
}

/* One command under the name that fits: its own, or an alias of it. */
static void offer_command(found *f, const sbx_cmd *c, const char *name, size_t n)
{
    char t[40], params[128];
    size_t k = n < sizeof t - 1u ? n : sizeof t - 1u;
    memcpy(t, name, k);
    t[k] = '\0';
    join(params, sizeof params, c->params, c->params[0] ? " \xe2\x80\x94 " : "", NULL);
    offer(f, 0, t, c->params[0] ? " " : "", params, c->help, NULL);
}

static void commands(found *f, const sbxhelp_ctx *x)
{
    size_t i, n = sbx_cmd_count();
    int pass;
    /* What fits whom the line is for, then the rest; names before aliases. */
    for (pass = 0; pass < 4; pass++)
        for (i = 0; i < n; i++) {
            const sbx_cmd *c = sbx_cmd_at(i);
            int fits = ((c->flags & SBX_C_AIRCRAFT) != 0) == (x->have_aircraft != 0);
            const char *a = c->aliases;
            if (fits != (pass % 2 == 0) || ((c->flags & SBX_C_ADMIN) && !x->admin) || (c->flags & SBX_C_HIDDEN) ||
                c->group == SBX_G_DEBUG)
                continue;
            if (pass < 2) {
                if (starts(c->name, f->word, f->len))
                    offer_command(f, c, c->name, strlen(c->name));
                continue;
            }
            while (f->len > 0 && *a != '\0') {
                size_t k = strcspn(a, " ");
                if (k >= f->len && starts(a, f->word, f->len) && !starts(c->name, f->word, f->len))
                    offer_command(f, c, a, k);
                a += k + (a[k] == ' ');
            }
        }
}

static void aircraft(found *f, const sbxhelp_ctx *x)
{
    size_t i;
    for (i = 0; f->len > 0 && i < x->nac; i++)
        if (starts(x->ac[i].callsign, f->word, f->len))
            offer(f, 1, x->ac[i].callsign, ", ", x->ac[i].type, " \xe2\x80\x94 ", x->ac[i].status);
}

static void files(found *f, const sbxhelp_ctx *x, int kind)
{
    size_t i;
    for (i = 0; i < x->nfiles; i++)
        if (x->files[i].kind == kind && starts(x->files[i].name, f->word, f->len))
            offer(f, 2, x->files[i].name, NULL, x->files[i].icao,
                  x->files[i].icao[0] && x->files[i].owner[0] ? " \xe2\x80\x94 " : "", x->files[i].owner);
}

static void sessions(found *f, const sbxhelp_ctx *x)
{
    size_t i;
    for (i = 0; i < x->nsessions; i++)
        if (starts(x->sessions[i].name, f->word, f->len))
            offer(f, 3, x->sessions[i].name, NULL, x->sessions[i].icao, x->sessions[i].icao[0] ? " \xe2\x80\x94 " : "",
                  x->sessions[i].owner);
}

/* The words among the choices of a command's first parameter: those in small
 * letters are typed as they are ("[status|on|off|rating NUMBER]"). */
static void words(found *f, const char *params)
{
    char t[40];
    const char *p = params;
    while (*p == '[')
        p++;
    for (;;) {
        size_t k = strcspn(p, "| ]"), i;
        for (i = 0; i < k && p[i] >= 'a' && p[i] <= 'z'; i++) {
        }
        if (k > 0 && i == k && k < sizeof t && k >= f->len && starts(p, f->word, f->len)) {
            memcpy(t, p, k);
            t[k] = '\0';
            offer(f, 4, t, p[k] == ' ' ? " " : NULL, NULL, NULL, NULL);
        }
        p += k + strcspn(p + k, "|]");
        if (*p != '|')
            return;
        p++;
    }
}

static int kind_of(const char *w, size_t n)
{
    static const char *const names[] = {"airport", "scenario", "saved"};
    int i;
    for (i = 0; i < 3; i++)
        if (n >= 2 && starts(names[i], w, n))
            return i + 1;
    return 0;
}

static void parameters(found *f, const sbxhelp_ctx *x, const sbx_cmd *c, const char *start)
{
    const char *n = c->name;
    if (strcmp(n, "airport") == 0)
        files(f, x, OA_SBX_AIRPORT);
    else if (strcmp(n, "scenario") == 0)
        files(f, x, OA_SBX_SCENARIO);
    else if (strcmp(n, "resume") == 0)
        files(f, x, OA_SBX_SAVED);
    else if (strcmp(n, "join") == 0)
        sessions(f, x);
    else if (strcmp(n, "sweatbox") == 0)
        words(f, x->admin ? c->params : "status");
    else if (strcmp(n, "rm") == 0) {
        size_t k = strcspn(start, " ");
        int kind = start + k < f->word + f->len ? kind_of(start, k) : 0;
        if (kind != 0) { /* the name: everything after the kind */
            const char *name = start + k;
            while (*name == ' ')
                name++;
            f->len = (size_t)(f->word + f->len - name);
            f->at += (size_t)(name - f->word);
            f->word = name;
            files(f, x, kind);
        } else if (start + k == f->word + f->len) {
            words(f, c->params);
        }
    } else if (start == f->word && strcspn(start, " ") == f->len) {
        words(f, c->params);
    }
    if (f->n == 0 && f->n < f->cap) {
        char head[96];
        join(head, sizeof head, c->name, c->params[0] ? " " : "", c->params);
        offer(f, 5, "", NULL, head, " \xe2\x80\x94 ", c->help);
    }
}

size_t sbxhelp_complete(const sbxhelp_ctx *x, const char *line, size_t n, oa_sbx_completion *out, size_t cap)
{
    char t[OA_SBX_LINE_MAX + 1], one[OA_SBX_LINE_MAX + 1], cs[16];
    const char *p = t, *next, *rest, *end;
    sbxhelp_ctx y = *x;
    const sbx_cmd *c;
    found f;
    size_t k;
    int addressed;
    if (cap == 0 || n > OA_SBX_LINE_MAX)
        return 0;
    memcpy(t, line, n);
    t[n] = '\0';
    end = t + n;
    if (sbx_cmd_address(t, cs, sizeof cs, &rest))
        y.have_aircraft = 1; /* for the commands after it too */
    while ((next = sbx_cmd_split(p, one, sizeof one)) != NULL)
        p = next; /* the last of several commands */
    while (*p == ' ')
        p++;
    memset(&f, 0, sizeof f);
    f.out = out;
    f.cap = cap;
    addressed = sbx_cmd_address(p, cs, sizeof cs, &rest);
    if (addressed) {
        p = rest;
        while (*p == ' ')
            p++;
        y.have_aircraft = 1;
    }
    k = strcspn(p, " ");
    f.word = p;
    f.at = (size_t)(p - t);
    f.len = k;
    if (p + k == end) {
        if (k == 0 && !addressed)
            return 0; /* nothing yet: everything is possible */
        commands(&f, &y);
        if (!addressed)
            aircraft(&f, &y);
        return f.n;
    }
    c = sbx_cmd_find(p, k);
    if (c == NULL)
        return 0;
    p += k;
    while (*p == ' ')
        p++;
    f.word = p;
    f.at = (size_t)(p - t);
    f.len = (size_t)(end - p);
    parameters(&f, &y, c, p);
    return f.n;
}
