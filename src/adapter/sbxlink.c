/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The sweatbox on the library's thread (see sbxlink.h). */
#include "adapter/sbxlink.h"

#include <stdlib.h>
#include <string.h>

#include "adapter/sbxhub.h"
#include "client/sweatbox.h"
#include "text/adapter.h"

struct sbxlink {
    sbxlink_config cfg;
    hub *h;
    sbxc *s;
    hub_cmd *first, *last;       /* calls waiting to be sent */
    /* Which of the client's numbers each of sbxc's is. At most SBXHUB_NUMBERS
     * are under way at once, so one that is has not been overwritten. */
    struct { uint32_t ours, theirs; int file; } map[SBXHUB_NUMBERS];
    size_t nmap;
    uint64_t lines;              /* sbxc's lines up to here are the hub's */
    uint32_t gen;                /* of the view published last */
    int shown;
    int online;
    uint64_t now;
};

static long long ms(uint64_t now) { return (long long)(now / 1000u); }

sbxlink *sbxlink_new(const sbxlink_config *cfg, hub *h)
{
    sbxlink *l = calloc(1, sizeof *l);
    if (l == NULL)
        return NULL;
    l->cfg = *cfg;
    l->h = h;
    l->s = sbxc_new();
    if (l->s == NULL) {
        free(l);
        return NULL;
    }
    return l;
}

/* A line of our own making about the client's command cmd. */
static void say(hub *h, uint32_t cmd, int kind, const char *text, long long at)
{
    oa_sbx_line x;
    size_t n = strlen(text);
    memset(&x, 0, sizeof x);
    x.cmd = cmd;
    x.kind = kind;
    x.at = at;
    memcpy(x.text, text, n < sizeof x.text ? n : sizeof x.text - 1u);
    hub_sbx_line(h, &x);
}

static void refuse(hub *h, const hub_cmd *c, const char *why, long long at)
{
    if (c->type == HUB_SBX_COMMAND)
        say(h, c->num, OA_SBX_L_SENT, (const char *)c->bytes, at);
    if (c->type != HUB_SBX_CANCEL)
        say(h, c->num, OA_SBX_L_ERROR, why, at);
}

static void refuse_all(sbxlink *l, const char *why)
{
    hub_cmd *c = l->first, *next;
    for (; c != NULL; c = next) {
        next = c->next;
        refuse(l->h, c, why, l->cfg.unix_s(l->cfg.ud));
        hub_cmd_free(l->h, c);
    }
    l->first = l->last = NULL;
}

/* ---- what goes to the hub ------------------------------------------------------------- */

static uint32_t theirs(const sbxlink *l, uint32_t ours)
{
    size_t i;
    for (i = 0; ours != 0 && i < SBXHUB_NUMBERS; i++)
        if (l->map[i].ours == ours)
            return l->map[i].theirs;
    return 0;
}

static void lines(sbxlink *l)
{
    const sbxc_line *p[32];
    size_t i, n;
    while ((n = sbxc_lines(l->s, l->lines, p, 32)) > 0)
        for (i = 0; i < n; i++) {
            oa_sbx_line x;
            sbx_line_from(p[i], &x);
            x.cmd = theirs(l, p[i]->cmd);
            x.aircraft = p[i]->aircraft != 0 ? l->cfg.id_of(l->cfg.ud, p[i]->aircraft) : 0;
            x.at = l->cfg.unix_s(l->cfg.ud) - (ms(l->now) - p[i]->at_ms) / 1000;
            l->lines = p[i]->seq;
            hub_sbx_line(l->h, &x);
        }
}

static void files(sbxlink *l)
{
    size_t i, done, all, n;
    char *data;
    for (i = 0; i < SBXHUB_NUMBERS; i++) {
        if (!l->map[i].file)
            continue;
        if (sbxc_progress(l->s, l->map[i].ours, &done, &all)) {
            hub_sbx_moved(l->h, l->map[i].theirs, done, all);
        } else {
            if (sbxc_take(l->s, l->map[i].ours, &data, &n))
                hub_sbx_fetched(l->h, l->map[i].theirs, data, n);
            l->map[i].file = 0;
        }
    }
}

static void show(sbxlink *l)
{
    const sbxc_view *v = sbxc_get(l->s);
    sbxsnap *s;
    if (l->shown && v->gen == l->gen)
        return;
    files(l); /* before its last line says that it is there */
    lines(l);
    if ((s = sbxsnap_make(v, l->cfg.id_of, l->cfg.ud)) == NULL)
        return; /* no memory: the next time */
    hub_sbx_view(l->h, s);
    l->gen = v->gen;
    l->shown = 1;
}

/* ---- the calls ---------------------------------------------------------------------------- */

void sbxlink_again(sbxlink *l) { l->shown = 0; }

void sbxlink_call(sbxlink *l, hub *h, hub_cmd *c, long long unix_s)
{
    if (l == NULL || !l->online) {
        refuse(h, c, T(adapter_sweatbox_not_connected), unix_s);
        hub_cmd_free(h, c);
        return;
    }
    c->next = NULL;
    if (l->last != NULL)
        l->last->next = c;
    else
        l->first = c;
    l->last = c;
}

static void cancel(sbxlink *l, uint32_t num)
{
    size_t i;
    for (i = 0; i < SBXHUB_NUMBERS; i++)
        if (l->map[i].file && l->map[i].theirs == num)
            (void)sbxc_cancel(l->s, l->map[i].ours, ms(l->now));
}

static void send_one(sbxlink *l, v2c *c, const hub_cmd *q)
{
    const char *bytes = (const char *)q->bytes;
    uint32_t n = 0;
    if (q->type == HUB_SBX_CANCEL) {
        cancel(l, q->num);
        return;
    }
    if (q->type == HUB_SBX_COMMAND)
        n = sbxc_command(l->s, c, q->aircraft != 0 ? l->cfg.sid_of(l->cfg.ud, q->aircraft) : 0, bytes, ms(l->now));
    else if (q->type == HUB_SBX_PUT)
        n = sbxc_upload(l->s, c, q->kind, q->name, bytes, q->n, ms(l->now));
    else
        n = sbxc_download(l->s, c, q->kind, q->name, ms(l->now));
    if (n == 0) {
        lines(l); /* those before it */
        refuse(l->h, q, T(adapter_sweatbox_not_sent), l->cfg.unix_s(l->cfg.ud));
        return;
    }
    l->map[l->nmap].ours = n;
    l->map[l->nmap].theirs = q->num;
    l->map[l->nmap].file = q->type != HUB_SBX_COMMAND;
    l->nmap = (l->nmap + 1u) % SBXHUB_NUMBERS;
}

void sbxlink_poll(sbxlink *l, v2c *c, uint64_t now, int publish)
{
    l->now = now;
    if (l->online && c != NULL && v2c_online(c)) {
        while (l->first != NULL && (l->first->type == HUB_SBX_CANCEL || l->cfg.may_send(l->cfg.ud))) {
            hub_cmd *q = l->first;
            l->first = q->next;
            if (l->first == NULL)
                l->last = NULL;
            send_one(l, c, q);
            hub_cmd_free(l->h, q);
        }
        sbxc_poll(l->s, c, ms(now));
    }
    if (publish)
        show(l);
}

int sbxlink_message(sbxlink *l, const v2_msg *m, uint64_t now)
{
    l->now = now;
    return sbxc_message(l->s, m, ms(now));
}

/* ---- life ------------------------------------------------------------------------------------ */

void sbxlink_online(sbxlink *l, v2c *c, uint64_t server_caps, uint64_t now, int quiet)
{
    l->online = 1;
    l->now = now;
    (quiet ? sbxc_again : sbxc_online)(l->s, c, server_caps, ms(now));
}

void sbxlink_offline(sbxlink *l)
{
    if (!l->online)
        return;
    l->online = 0;
    sbxc_offline(l->s);
    refuse_all(l, T(adapter_sweatbox_connection_lost));
}

void sbxlink_free(sbxlink *l)
{
    if (l == NULL)
        return;
    sbxlink_offline(l);
    lines(l);
    sbxc_free(l->s);
    free(l);
}
