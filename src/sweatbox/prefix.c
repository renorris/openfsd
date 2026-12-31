/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* "ksfo/28r": the airport in front of a place, for the commands that name one (SBX_C_PLACES). It is cut off, and the command is
 * carried out as if that were the only airport. Also "@ksfo/b12", and "ksfo 28r" where that can mean nothing else. */
#include <stdlib.h>
#include <string.h>

#include "sweatbox/obey.h"
#include "text/sweatbox.h"

/* These have a list for a whole airport, or no place in front of the number: its code can stand alone. */
static int code_alone(const char *cmd)
{
    static const char *const C[] = {"ops", "procs", "chart", "topalt", "arrivals", "departures", "return", "active"};
    size_t i;
    for (i = 0; i < sizeof C / sizeof *C && strcmp(C[i], cmd) != 0; i++) {
    }
    return i < sizeof C / sizeof *C;
}

/* The n bytes at p are the code of an airport of the session, of the navigation data, or that whoever has the simulation knows: 2;
 * without navigation data, they look like one: 1. */
static int is_code(const sbx_sim *s, const char *p, size_t n, char icao[8])
{
    size_t i, letters = 0;
    sbx_pt at;
    if (n < 2u || n > 7u)
        return 0;
    for (i = 0; i < n; i++) {
        icao[i] = upper(p[i]);
        letters += icao[i] >= 'A' && icao[i] <= 'Z';
        if (!(icao[i] >= 'A' && icao[i] <= 'Z') && !(icao[i] >= '0' && icao[i] <= '9'))
            return 0;
    }
    icao[n] = '\0';
    if (sim_slot(s, icao) >= 0)
        return 2;
    if (sbx_type_find(icao) != NULL)
        return 0;
    if (s->nav != NULL && sbx_nav_airport(s->nav, icao) != SBX_NAV_NONE)
        return 2;
    if (s->cfg.where != NULL && s->cfg.where(s->cfg.ud, icao, &at))
        return 2;
    return s->nav == NULL && n == 4u && letters == 4u;
}

static void small_word(char *out, size_t cap, const char *p, size_t n)
{
    size_t i;
    while (n > 0 && p[n - 1u] == ',')
        n--;
    for (i = 0; i < n && i + 1u < cap; i++)
        out[i] = p[i] >= 'A' && p[i] <= 'Z' ? (char)(p[i] - 'A' + 'a') : p[i];
    out[i] = '\0';
}

int prefix_cut(const sbx_sim *s, const sbx_field *own, const sbx_cmd *cmd, char *args, char icao[8])
{
    int found = 0, first = 1, whole = strcmp(cmd->name, "dct") == 0 || strcmp(cmd->name, "land") == 0; /* they take names with a slash */
    char *p = args;
    icao[0] = '\0';
    if (!(cmd->flags & SBX_C_PLACES))
        return 0;
    for (;; first = 0) {
        char word[40], rest[40], code[8];
        size_t n, k, cut = 0;
        char *q, *slash;
        int is;
        p += strspn(p, " \t");
        n = strcspn(p, " \t");
        small_word(word, sizeof word, p, n);
        if (n == 0 || strcmp(word, "rte") == 0) /* what follows is a route: its slashes are its own */
            return found;
        q = p + (*p == '@');
        slash = memchr(p, '/', n);
        if (slash != NULL && slash + 1 < p + n && (is = is_code(s, q, (size_t)(slash - q), code)) != 0 && (*p == '@' || !nav_reads_place(word)) &&
            sbx_apt_find(&own->apt, 0, word + (*p == '@'), NULL) < 0) { /* it has no stand of that name */
            small_word(rest, sizeof rest, slash + 1, (size_t)(p + n - slash - 1));
            if (*p == '@' || nav_reads_place(rest) || (!whole && is == 2))
                cut = (size_t)(slash + 1 - q);
        } else if (slash == NULL && *p != '@' && !whole && is_code(s, p, n, code) == 2 && (n == 4u || sim_slot(s, code) >= 0)) {
            const char *next = p + n + strspn(p + n, " \t");
            small_word(rest, sizeof rest, next, strcspn(next, " \t"));
            if (nav_reads_place(rest) || (first && code_alone(cmd->name)))
                cut = (size_t)(next - p);
        }
        if (cut > 0 && (!found || strcmp(code, icao) == 0)) { /* a second airport stays, and is refused as a name */
            for (k = 0; k == 0 || q[k - 1u] != '\0'; k++)
                q[k] = q[cut + k];
            memcpy(icao, code, sizeof code);
            found = 1;
            n = strcspn(p, " \t");
        }
        p += n;
    }
}

int prefix_read(call *k, char *args)
{
    const sbx_sim *s = k->s;
    int slot;
    k->at = -1;
    if (!prefix_cut(s, sim_field_of(s, k->c != NULL ? k->c->slot : s->here), k->cmd, args, k->icao))
        return 0;
    slot = sim_slot(s, k->icao);
    if (slot < 0)
        return obey_refuse(k, TL(s->cfg.lang, sweatbox_refused_airport_not_here), k->icao);
    k->at = slot;
    return 0;
}

/* These say where it goes from now on: whatever it does at the other airport is over. */
static int goes_there(const char *cmd)
{
    static const char *const C[] = {"app", "ptac", "loc", "visual", "circle", "sidestep", "cl", "return", "dct", "land",
                                    "elc", "eld",  "elb", "erc",    "erd",    "erb",      "ef"};
    size_t i;
    for (i = 0; i < sizeof C / sizeof *C && strcmp(C[i], cmd) != 0; i++) {
    }
    return i < sizeof C / sizeof *C;
}

/* "return", and no more than at which altitude: where it came from. */
static int came_from(const call *k)
{
    char w[8];
    (void)next_word(k->args, w, sizeof w);
    copy_upper(w, sizeof w, w);
    return strcmp(k->cmd->name, "return") == 0 && !k->c->pub.on_ground && (w[0] == '\0' || strcmp(w, "AT") == 0) ? sim_slot(k->s, k->c->from) : -1;
}

int prefix_obey(call *k)
{
    sbx_sim *s = k->s;
    ac *c = (k->cmd->flags & SBX_C_AIRCRAFT) ? k->c : NULL;
    text_lang l = s->cfg.lang;
    if (k->at < 0 && c != NULL && s->nfield > 1u && (k->at = came_from(k)) >= 0)
        copy_str(k->icao, sizeof k->icao, c->from);
    if (k->at < 0)
        return 0;
    s->named = k->home = 1;
    if (c == NULL) {
        sim_about_slot(s, (unsigned)k->at);
        return 0;
    }
    if (c->slot == (unsigned)k->at)
        return 0;
    if (c->pub.on_ground)
        return obey_refuse(k, TL(l, sweatbox_refused_is_at_airport), s->f->apt.icao);
    if (!sim_can_rebind(s, c, (unsigned)k->at) && goes_there(k->cmd->name) && c->nav != NAV_LIFT &&
        c->pub.alt_ft > sim_field(s) + 400.0) { /* else it has just taken off */
        k->undo = 1;
        obey_break_off(k);
        fly_free(c);
        fms_uncleared(c);
    }
    if (c->pub.alt_ft < sim_field_of(s, (unsigned)k->at)->apt.field_ft + 200.0)
        return obey_refuse(k, TL(l, sweatbox_refused_too_low_for), k->icao);
    if (!sim_can_rebind(s, c, (unsigned)k->at))
        return obey_refuse(k, TL(l, sweatbox_refused_busy_at_airport), s->f->apt.icao, k->icao);
    k->undo = 1;
    return sim_rebind(s, c, (unsigned)k->at);
}

int sbx_sim_line_wants(const sbx_sim *s, uint32_t id, const char *line, char icao[8])
{
    char plain[SBX_PLAIN_MAX], clean[2u * SBX_LINE_MAX], args[SBX_LINE_MAX + 1], w[24];
    const ac *c = (const ac *)(const void *)sbx_sim_get(s, id); /* its first member */
    const sbx_cmd *cmd;
    const char *p;
    icao[0] = '\0';
    copy_text(clean, sizeof clean, line);
    if (id != 0 && sbx_cmd_plain(clean, plain, sizeof plain) < 0)
        return 0;
    cmd = sbx_cmd_read(id != 0 ? plain : clean, id != 0, &p);
    while (cmd != NULL && (strcmp(cmd->name, "in") == 0 || strcmp(cmd->name, "at") == 0)) {
        p = strcmp(cmd->name, "at") == 0 ? sbx_cmd_behind_when(p) : next_word(p, w, sizeof w);
        cmd = sbx_cmd_read(p, id != 0, &p);
    }
    if (cmd == NULL || strlen(p) > SBX_LINE_MAX)
        return 0;
    copy_str(args, sizeof args, p);
    if (prefix_cut(s, sim_field_of(s, c != NULL ? c->slot : s->here), cmd, args, icao) && sim_slot(s, icao) < 0)
        return 1;
    icao[0] = '\0';
    return 0;
}
