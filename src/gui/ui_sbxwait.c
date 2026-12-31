/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The Control tab: what was asked of the server and is not here yet, and how that looks. A session that begins, a scenario, the layout of
 * an airport and the navigation data can take from a moment to a minute. What was pressed shows at once that it was; anything else is
 * said only after a moment, so that nothing flashes with a server that is quick. See ui_sbxctl.h. */
#include "gui/ui_sbxctl.h"

#include <string.h>

#include "sweatbox/cmd.h"

#define MOMENT_S 0.25    /* what takes no longer than this is not worth a word */
#define LONG_S 4.0       /* and after this one wants to know how long it can be */
#define SESSION_S 3.0    /* the server has said yes: the session itself comes a little later */
#define ASKED_S 2.0      /* so does an airport's place among those of the session */

/* What this line is about, WAIT_NOTHING: nothing that takes long; and the name in it. */
static int what_of(const char *line, const char **name)
{
    static const struct {
        const char *cmd;
        int what, named; /* named: without a name it only asks, or lists them */
    } IS[] = {{"airport", WAIT_AIRPORT, 1}, {"scenario", WAIT_SCENARIO, 1}, {"resume", WAIT_SAVED, 1}, {"join", WAIT_JOIN, 0},
              {"open", WAIT_OPEN, 0},       {"skip", WAIT_SKIP, 1}};
    const size_t n = strcspn(line, " ");
    const sbx_cmd *c = sbx_cmd_find(line, n);
    size_t i;
    *name = line + n + strspn(line + n, " ");
    for (i = 0; c != NULL && i < sizeof IS / sizeof IS[0]; i++)
        if (strcmp(c->name, IS[i].cmd) == 0)
            return IS[i].named && (*name)[0] == '\0' ? WAIT_NOTHING : IS[i].what;
    return WAIT_NOTHING;
}

/* The one that was asked last; what brings something counts before the clock that runs ahead. */
static void find_asked(ctl *t)
{
    ctl_wait *w = &t->wait;
    const ctl_sent *best = NULL;
    const char *name = "", *of;
    int i, what = WAIT_NOTHING;
    for (i = 0; i < SENT_MAX; i++) {
        const ctl_sent *s = &t->sent[i];
        const int is = s->cmd != 0 && s->why == FOR_NOTHING ? what_of(s->line, &of) : WAIT_NOTHING;
        if (is == WAIT_NOTHING || !sbxc_pending(sbw_box(t->w), s->cmd))
            continue;
        if (best != NULL && (what == WAIT_SKIP) == (is == WAIT_SKIP) ? s->cmd < best->cmd : is == WAIT_SKIP && best != NULL)
            continue;
        best = s;
        what = is;
        name = of;
    }
    if (best != NULL) {
        w->what = what;
        w->cmd = best->cmd;
        w->since = best->at;
        w->done = 0.0;
        gw_copy(w->name, sizeof w->name, name);
        return;
    }
    if (w->what > WAIT_SKIP && t->s == NULL && t->result[w->cmd % sizeof t->result] == 1) {
        w->done = w->done > 0.0 ? w->done : t->now;
        if (t->now - w->done < SESSION_S)
            return;
    }
    w->what = WAIT_NOTHING;
}

/* The airport that the map is at, or goes to, while its layout is on its way. "" none. */
static const char *layout_awaited(const ctl *t)
{
    const ctl_ground *g = &t->ground;
    const sbxc_airport *a;
    sbx_pt at;
    if (t->s == NULL)
        return "";
    if (g->go[0] == '\0' && ctl_ground_loads(t, &at)[0] != '\0')
        return g->looks;
    a = g->go[0] != '\0' ? ctl_airport_named(t, g->go) : sbxc_airport_of(sbw_box(t->w), g->at);
    if (a == NULL)
        return g->go[0] != '\0' && (t->wait.what == WAIT_AIRPORT || t->now - g->go_since < ASKED_S) ? g->go : "";
    return a->file == NULL && a->r.state != V2_SBX_APT_NOBODY ? a->r.icao : "";
}

void ctl_wait_frame(ctl *t)
{
    ctl_wait *w = &t->wait;
    const char *at;
    w->spins = 0;
    w->wake = 0.0;
    find_asked(t);
    if (w->said != 0 && ctl_off_load(t) == 0) { /* "Wait until it is here": here it is */
        if (w->said == sbw_say_no(t->w))
            sbw_unsay(t->w);
        w->said = 0;
    }
    at = layout_awaited(t);
    if (strcmp(at, w->at) != 0) {
        gw_copy(w->at, sizeof w->at, at);
        w->at_since = t->now;
    }
}

int ctl_waits_for(const ctl *t, int what, const char *name) { return t->wait.what == what && strcmp(t->wait.name, name) == 0; }

int ctl_fetches(const ctl *t, int kind, const char *name)
{
    int i;
    for (i = 0; i < SENT_MAX; i++)
        if (t->sent[i].cmd != 0 && t->sent[i].why == FOR_EDIT && t->sent[i].file == kind && strcmp(t->sent[i].line, name) == 0 &&
            sbxc_pending(sbw_box(t->w), t->sent[i].cmd))
            return 1;
    return 0;
}

int ctl_off_load(const ctl *t)
{
    return ctl_off_net(t) ? ctl_off_net(t)
           : t->wait.what > WAIT_AIRPORT || (t->s == NULL && t->wait.what != WAIT_NOTHING) ? LOOK_WHY(OFF_LOADING) : 0;
}

int ctl_wait_shown(ctl *t, double since)
{
    const double at = since + MOMENT_S;
    if (t->now >= at)
        return 1;
    if (t->wait.wake <= 0.0 || at < t->wait.wake)
        t->wait.wake = at;
    return 0;
}

void ctl_spinner(ctl *t, float cx, float cy, float r, struct nk_color c)
{
    gw_spinner(nk_window_get_canvas(t->f->ctx), cx, cy, r, t->f->now, c);
    t->wait.spins = 1;
}

/* What was asked, in words. */
static void asked(const ctl *t, char *z, size_t cap)
{
    const ctl_wait *w = &t->wait;
    switch (w->what) {
    case WAIT_AIRPORT: (void)text_snprintf(z, cap, T(gui_sweatbox_wait_airport), w->name); break;
    case WAIT_SCENARIO: (void)text_snprintf(z, cap, T(gui_sweatbox_wait_scenario), w->name); break;
    case WAIT_SAVED: (void)text_snprintf(z, cap, T(gui_sweatbox_wait_saved), w->name); break;
    case WAIT_JOIN: gw_copy(z, cap, T(gui_sweatbox_wait_join)); break;
    case WAIT_OPEN: gw_copy(z, cap, T(gui_sweatbox_wait_open)); break;
    case WAIT_SKIP: gw_copy(z, cap, T(gui_sweatbox_wait_skip)); break;
    default: z[0] = '\0'; break;
    }
}

const char *ctl_wait_long(ctl *t, double since)
{
    if (t->now - since >= LONG_S)
        return T(gui_sweatbox_wait_long);
    if (t->wait.wake <= 0.0 || since + LONG_S < t->wait.wake)
        t->wait.wake = since + LONG_S;
    return "";
}

void ctl_wait_words(ctl *t, char *z, size_t cap)
{
    const char *more = ctl_wait_long(t, t->wait.since);
    size_t n;
    asked(t, z, cap);
    n = strlen(z);
    if (more[0] != '\0' && n + 1u < cap) { /* two sentences, one after the other */
        z[n] = ' ';
        gw_copy(z + n + 1u, cap - n - 1u, more);
    }
}

int ctl_wait_map(ctl *t, char *z, size_t cap, int *percent, double *since)
{
    const ctl_wait *w = &t->wait;
    size_t done, all;
    *percent = -1;
    *since = w->since;
    if (w->what > WAIT_AIRPORT)
        asked(t, z, cap);
    else if (w->at[0] != '\0') {
        *since = w->at_since;
        if (sbxc_layout_progress(sbw_box(t->w), w->at, &done, &all) && all > 0) {
            *percent = (int)(done * 100u / all);
            (void)text_snprintf(z, cap, T(gui_sweatbox_wait_airport_part), w->at, *percent);
        } else
            (void)text_snprintf(z, cap, T(gui_sweatbox_wait_airport), w->at);
    } else if (w->what == WAIT_SKIP)
        asked(t, z, cap);
    else
        return 0;
    return ctl_wait_shown(t, *since) ? 2 : 1;
}
