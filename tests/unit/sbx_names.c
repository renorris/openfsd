/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

#include "sbx_names.h"

#include <stdio.h>
#include <string.h>

#include "sweatbox/cmd.h"
#include "sweatbox/fms.h"
#include "sweatbox/internal.h"

typedef struct {
    char first[128], said[256];
    int shows;               /* a line is the head of the part that is looked for */
    const char *part;
} heard;

static void hear(void *ud, const char *line)
{
    heard *h = ud;
    if (h->first[0] == '\0')
        copy_str(h->first, sizeof h->first, line);
    if (h->part != NULL && strcmp(line, h->part) == 0)
        h->shows = 1;
}

static int obeys(sbx_sim *s, uint32_t id, const char *line, heard *h, const char *part)
{
    memset(h, 0, sizeof *h);
    h->part = part;
    return sbx_sim_command(s, id, line, hear, h) == 0;
}

static void count(sbx_names *n, int good, const char *line, const heard *h)
{
    n->commands++;
    if (good)
        return;
    if (n->wrong++ == 0)
        (void)text_snprintf(n->first, sizeof n->first, "%s: %.120s", line, h->first);
}

/* It has the approach, from that transition. */
static int has(sbx_sim *s, uint32_t id, const char *app, const char *trans)
{
    const ac *c = sim_get(s, id);
    return c != NULL && c->plan != NULL && strcmp(c->plan->app, app) == 0 && (trans == NULL || strcmp(c->plan->app_trans, trans) == 0);
}

static void shown(const sbx_nav_route *r, char out[24]) { sbx_app_words(out, 24, r->type, r->id, r->rwy); }

/* Has another approach the same words? */
static int alike(const sbx_nav_route *r, size_t n, size_t at)
{
    char mine[24], other[24];
    size_t i;
    shown(&r[at], mine);
    for (i = 0; i < n; i++) {
        if (i == at || r[i].part != SBX_NR_FINAL || strcmp(r[i].id, r[at].id) == 0)
            continue;
        shown(&r[i], other);
        if (strcmp(mine, other) == 0)
            return 1;
    }
    return 0;
}

static void approach(sbx_sim *s, uint32_t id, const sbx_nav_route *r, size_t n, size_t at, sbx_names *out)
{
    const char *app = r[at].id;
    char name[3][24], line[120], part[48];
    size_t i, k, x, names = 3;
    heard h;
    copy_str(name[0], sizeof name[0], app);
    shown(&r[at], name[1]);
    for (i = k = 0; name[1][i] != '\0'; i++) /* "ils28l" */
        if (name[1][i] != ' ')
            name[2][k++] = (char)(name[1][i] >= 'A' && name[1][i] <= 'Z' ? name[1][i] + 32 : name[1][i]);
    name[2][k] = '\0';
    out->approaches++;
    if (alike(r, n, at)) {
        out->alike++;
        names = 1;
    }
    for (x = 0; x < names; x++) {
        static const char *const verb[] = {"expect", "app"};
        int straight;
        for (i = 0; i < 2; i++) {
            (void)snprintf(line, sizeof line, "%s %s", verb[i], name[x]);
            count(out, obeys(s, id, line, &h, NULL) && has(s, id, app, NULL), line, &h);
        }
        (void)snprintf(line, sizeof line, "chart %s", name[x]);
        (void)snprintf(part, sizeof part, "%s %s", app, r[at].rwy);
        count(out, obeys(s, id, line, &h, part) && h.shows, line, &h);
        (void)snprintf(line, sizeof line, "ptac 250 4000 %s", name[x]);
        straight = obeys(s, id, line, &h, NULL); /* not every final can be joined from a heading */
        count(out, !straight || has(s, id, app, NULL), line, &h);
        (void)sbx_sim_command(s, id, "fh 090", NULL, NULL);
        for (k = 0; k < n; k++) {
            const char *t = r[k].trans;
            if (strcmp(r[k].id, app) != 0 || r[k].part != SBX_NR_TRANSITION)
                continue;
            out->transitions += x == 0;
            for (i = 0; i < 2; i++) {
                (void)snprintf(line, sizeof line, "%s %s %s", verb[i], name[x], t);
                count(out, obeys(s, id, line, &h, NULL) && has(s, id, app, t), line, &h);
                (void)snprintf(line, sizeof line, "%s %s from %s", verb[i], name[x], t);
                count(out, obeys(s, id, line, &h, NULL) && has(s, id, app, t), line, &h);
            }
            (void)snprintf(line, sizeof line, "chart %s %s", name[x], t);
            (void)snprintf(part, sizeof part, "%s %s", app, t);
            count(out, obeys(s, id, line, &h, part) && h.shows, line, &h);
            (void)snprintf(line, sizeof line, "ptac 250 4000 %s %s", name[x], t);
            count(out, obeys(s, id, line, &h, NULL) == straight && (!straight || has(s, id, app, NULL)), line, &h);
            (void)sbx_sim_command(s, id, "fh 090", NULL, NULL);
        }
        for (k = 0; k < r[at].nleg && !(r[at].leg[k].flags & SBX_NL_MISSED); k++) { /* "from CI28L" */
            const sbx_nav_pt *q = r[at].leg[k].fix != SBX_NAV_NONE ? sbx_nav_point(s->nav, r[at].leg[k].fix) : NULL;
            if (q == NULL || !fapp_enters(s, s->f->apt.icao, app, q->id))
                continue;
            (void)snprintf(line, sizeof line, "expect %s %s", name[x], q->id);
            count(out, obeys(s, id, line, &h, NULL) && has(s, id, app, NULL), line, &h);
        }
    }
}

/* A departure or an arrival: only `chart` takes it from an aircraft that is not to fly it. */
static void route(sbx_sim *s, uint32_t id, const sbx_nav_route *r, size_t n, size_t at, sbx_names *out)
{
    char line[120], part[48];
    size_t i, k;
    heard h;
    out->routes++;
    (void)snprintf(line, sizeof line, "chart %s", r[at].id);
    count(out, obeys(s, id, line, &h, NULL) && strncmp(h.first, r[at].id, strlen(r[at].id)) == 0, line, &h);
    for (k = at; k < n && strcmp(r[k].id, r[at].id) == 0 && r[k].kind == r[at].kind; k++) {
        if (r[k].part != SBX_NR_ENROUTE)
            continue;
        out->transitions++;
        (void)snprintf(part, sizeof part, "%s %s", r[k].id, r[k].trans);
        for (i = 0; i < 4; i++) {
            const char *a = i < 2 ? r[k].id : r[k].trans, *b = i < 2 ? r[k].trans : r[k].id;
            (void)snprintf(line, sizeof line, i % 2 == 0 ? "chart %s %s" : "chart %s.%s", a, b);
            count(out, obeys(s, id, line, &h, part) && h.shows, line, &h);
        }
    }
}

void sbx_names_try(sbx_sim *s, uint32_t id, sbx_names *n)
{
    const sbx_nav_route *r;
    size_t i, k = sbx_nav_routes(s->nav, s->f->apt.icao, &r);
    memset(n, 0, sizeof *n);
    for (i = 0; i < k; i++) {
        if (r[i].kind == SBX_NP_APPROACH) {
            if (r[i].part == SBX_NR_FINAL)
                approach(s, id, r, k, i, n);
        } else if (i == 0 || r[i - 1u].kind != r[i].kind || strcmp(r[i - 1u].id, r[i].id) != 0)
            route(s, id, r, k, i, n);
    }
}
