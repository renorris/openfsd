/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What someone may have meant who wrote a word that is no command: the words
 * people try first lead to the right one, a slip of the fingers to the
 * nearest. */
#include <string.h>

#include "v2srv/sweatbox.h"

static const sb_hint_row rows[] = {
    {"status state show where look position report", "For one aircraft", "info", ""},
    {"planes aircraft traffic all", "The aircraft", "list", ""},
    {"delete remove kill despawn erase", "To delete an aircraft", "del", ""},
    {"new create spawn insert", "To add an aircraft", "add", "i l j RUNWAY 10"},
    {"takeoff depart departure cleared", "For takeoff", "cto", ""},
    {"clear clearance", "For takeoff: cto. To land", "app", "RUNWAY, or fs in the pattern"},
    {"landing", "To land", "app", "RUNWAY, or fs in the pattern"},
    {"lineup line luaw", "To line up", "pos", ""},
    {"goaround go-around abort", "To go around", "ga", ""},
    {"heading hdg turn vector", "For a heading", "fh", "180 (tl to the left, tr to the right)"},
    {"left", "For a left turn", "tl", "180"},
    {"right", "For a right turn", "tr", "180"},
    {"climb descend altitude alt level maintain", "For an altitude", "cm", "6000"},
    {"direct proceed", "To fly direct", "dct", "RUNWAY"},
    {"approach ils final visual", "To the final of a runway", "app", "RUNWAY"},
    {"pattern circuit", "The commands of the pattern", "help", "pattern"},
    {"wait halt", "To stop taxiing", "hold", ""},
    {"push pushback", "To leave a stand", "taxi", "PATH RUNWAY"},
    {"continue", "After a pause: un. After hold", "res", ""},
    {"start run play begin unfreeze", "To go on after a pause", "un", ""},
    {"freeze", "To pause", "p", ""},
    {"rewind undo", "To go back in time", "back", "60"},
    {"forward ff fast", "To go forward in time", "skip", "60"},
    {"squawk code transponder", "For a code", "sq", "3401"},
    {"ident", "To ident", "id", ""},
    {"tell speak radio text", "The pilot says something", "say", "118.600 TEXT"},
    {"plan flightplan route", "To file a flight plan", "help", "fp"},
    {"callsign", "Another callsign", "rename", "CALLSIGN"},
    {"load", "To load", "airport", "NAME, or scenario NAME"},
    {"runways runway", "The runways", "airport", ""},
    {"stand gate gates parking", "The stands", "stands", ""},
    {"library file", "What is on the server", "files", ""},
    {"quit exit bye", "To leave the session", "leave", ""},
    {"end finish", "To end the session", "close", ""},
    {"invite", "To let someone in", "allow", "CALLSIGN"},
    {"operators users", "Who is in the session", "who", ""},
    {"frequency", "The session's frequency", "freq", ""},
    {"commands ? h man", "The commands", "help", ""},
};

const sb_hint_row *sb_hint_at(size_t i) { return i < sizeof rows / sizeof rows[0] ? &rows[i] : NULL; }

/* Is w one of the words of a list with blanks between them? */
static int listed(const char *list, const char *w)
{
    size_t n = strlen(w);
    while (*list) {
        size_t k = strcspn(list, " ");
        if (k == n && sb_same_n(list, w, k))
            return 1;
        list += k + (list[k] == ' ');
    }
    return 0;
}

static char low(char c) { return (char)(c >= 'A' && c <= 'Z' ? c + 32 : c); }

/* Letters to change, add, leave out or swap to make b of a; more than 2 is 3. */
#define NEAR_MAX 12u
static unsigned apart(const char *a, size_t na, const char *b, size_t nb)
{
    unsigned d[NEAR_MAX + 1][NEAR_MAX + 1];
    size_t i, j;
    if (na > NEAR_MAX || nb > NEAR_MAX || na > nb + 2u || nb > na + 2u)
        return 3;
    for (i = 0; i <= na; i++)
        d[i][0] = (unsigned)i;
    for (j = 0; j <= nb; j++)
        d[0][j] = (unsigned)j;
    for (i = 1; i <= na; i++)
        for (j = 1; j <= nb; j++) {
            unsigned x = d[i - 1u][j - 1u] + (low(a[i - 1u]) != low(b[j - 1u]));
            if (d[i - 1u][j] + 1u < x)
                x = d[i - 1u][j] + 1u;
            if (d[i][j - 1u] + 1u < x)
                x = d[i][j - 1u] + 1u;
            if (i > 1 && j > 1 && low(a[i - 1u]) == low(b[j - 2u]) && low(a[i - 2u]) == low(b[j - 1u]) &&
                d[i - 2u][j - 2u] + 1u < x)
                x = d[i - 2u][j - 2u] + 1u;
            d[i][j] = x;
        }
    return d[na][nb] > 2u ? 3u : d[na][nb];
}

static const char *nearest(const char *w)
{
    size_t n = strlen(w), i;
    unsigned best = n < 3 ? 0 : n < 5 ? 1 : 2; /* no further than this */
    const char *found = NULL;
    for (i = 0; i < sbx_cmd_count(); i++) {
        const sbx_cmd *c = sbx_cmd_at(i);
        const char *p = c->name;
        int alias = 0;
        if (c->flags & SBX_C_HIDDEN)
            continue;
        while (*p || !alias) {
            size_t k = strcspn(p, " ");
            unsigned d = k >= 3 ? apart(w, n, p, k) : 3u;
            if (d < best || (d == best && d > 0 && found == NULL)) {
                best = d;
                found = c->name;
            }
            p += k + (p[k] == ' ');
            if (*p == '\0') {
                if (alias)
                    break;
                alias = 1;
                p = c->aliases;
            }
        }
    }
    return found;
}

void sb_hint(const char *w, sb_text *t)
{
    const char *n;
    size_t i;
    for (i = 0; i < sizeof rows / sizeof rows[0]; i++)
        if (listed(rows[i].words, w)) {
            sbt_cat(t, " ", rows[i].what, ": ", rows[i].cmd, *rows[i].more ? " " : "", rows[i].more, (const char *)NULL);
            return;
        }
    if ((n = nearest(w)) != NULL)
        sbt_cat(t, " Did you mean ", n, "?", (const char *)NULL);
    else
        sbt_cat(t, " See: help", (const char *)NULL);
}
