/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What someone may have meant who wrote a word that is no command: the words
 * people try first lead to the right one, a slip of the fingers to the
 * nearest. The words are the same in every language, as the commands are. */
#include <string.h>

#include "v2srv/sweatbox.h"

#include "text/server.h"

#define GROUP_WORDS                                                                                       \
    "", "adding aircraft", "ground", "takeoff departure", "air flying", "navigation nav",                 \
    "approaches approach", "pattern landing", "transponder radio xpdr", "plan flightplan",                \
    "simulation sim", "session sessions", "file files", "debugging debug"
const char *const sb_group_words[SBX_G_COUNT] = {GROUP_WORDS};
/* Does not compile when a group of sweatbox/cmd.h has no words here. */
typedef char every_group_has_words[sizeof((const char *const[]){GROUP_WORDS}) == sizeof sb_group_words ? 1 : -1];

static const sb_hint_row rows[] = {
    {"status state show look position", "info", TR(server_sweatbox_hint_info)},
    {"planes aircraft traffic all", "list", TR(server_sweatbox_hint_list)},
    {"delete remove kill despawn erase", "del", TR(server_sweatbox_hint_delete)},
    {"new create spawn insert", "add", TR(server_sweatbox_hint_add)},
    {"takeoff departure cleared", "cto", TR(server_sweatbox_hint_takeoff)},
    {"clear clearance", "app", TR(server_sweatbox_hint_clear)},
    {"landing", "app", TR(server_sweatbox_hint_land)},
    {"lineup line luaw", "pos", TR(server_sweatbox_hint_line_up)},
    {"goaround go-around abort", "ga", TR(server_sweatbox_hint_go_around)},
    {"heading hdg turn vector", "fh", TR(server_sweatbox_hint_heading)},
    {"left", "tl", TR(server_sweatbox_hint_left)},
    {"right", "tr", TR(server_sweatbox_hint_right)},
    {"climb descend altitude alt maintain", "cm", TR(server_sweatbox_hint_altitude)},
    {"approach ils rnav rnp vor ndb gls final", "app", TR(server_sweatbox_hint_approach)},
    {"localizer localiser", "loc", TR(server_sweatbox_hint_localizer)},
    {"holding racetrack", "hfix", TR(server_sweatbox_hint_holding)},
    {"airway airways", "via", TR(server_sweatbox_hint_airway)},
    {"waypoint point intersection navaid", "fix", TR(server_sweatbox_hint_fix)},
    {"dme", "arc", TR(server_sweatbox_hint_arc)},
    {"procedure charts transition", "procs", TR(server_sweatbox_hint_procedures)},
    {"when if after", "at", TR(server_sweatbox_hint_when)},
    {"navigate navigation nav", "rejoin", TR(server_sweatbox_hint_navigation)},
    {"pattern circuit", "help", TR(server_sweatbox_hint_pattern)},
    {"wait halt", "hold", TR(server_sweatbox_hint_hold)},
    {"continue", "res", TR(server_sweatbox_hint_continue)},
    {"start run play begin unfreeze", "un", TR(server_sweatbox_hint_start)},
    {"freeze", "p", TR(server_sweatbox_hint_pause)},
    {"rewind undo", "back", TR(server_sweatbox_hint_back)},
    {"forward ff fast", "skip", TR(server_sweatbox_hint_forward)},
    {"squawk code transponder", "sq", TR(server_sweatbox_hint_squawk)},
    {"ident", "id", TR(server_sweatbox_hint_ident)},
    {"tell speak radio text", "say", TR(server_sweatbox_hint_say)},
    {"plan flightplan", "help", TR(server_sweatbox_hint_plan)},
    {"callsign", "rename", TR(server_sweatbox_hint_rename)},
    {"load", "airport", TR(server_sweatbox_hint_load)},
    {"runways runway", "airport", TR(server_sweatbox_hint_runways)},
    {"stand gate gates parking", "stands", TR(server_sweatbox_hint_stands)},
    {"library file", "files", TR(server_sweatbox_hint_files)},
    {"quit bye", "leave", TR(server_sweatbox_hint_leave)},
    {"end finish", "close", TR(server_sweatbox_hint_close)},
    {"invite", "allow", TR(server_sweatbox_hint_allow)},
    {"operators users", "who", TR(server_sweatbox_hint_who)},
    {"frequency", "freq", TR(server_sweatbox_hint_frequency)},
    {"commands ? h man", "help", TR(server_sweatbox_hint_commands)},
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

void sb_hint(const char *w, text_lang lang, sb_text *t)
{
    const char *n;
    size_t i;
    for (i = 0; i < sizeof rows / sizeof rows[0]; i++)
        if (listed(rows[i].words, w)) {
            sbt_cat(t, text_get(lang, rows[i].text), (const char *)NULL);
            return;
        }
    if ((n = nearest(w)) != NULL)
        sbt_put(t, TL(lang, server_sweatbox_hint_nearest), n);
    else
        sbt_put(t, "%s", TL(lang, server_sweatbox_hint_see_help));
}
