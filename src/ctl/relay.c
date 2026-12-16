/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* ctl relay: forwards edge-to-edge messages and datagrams between edges
 * that connect to it. Stateless beyond its links: an edge that loses its
 * relay goes direct or through another one (plane.c). It registers with
 * the core like an edge (edge.c, core link only) to learn which keys
 * belong to which edges. */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "ctl/edge.h"

#define RELAY_MAX_EDGES 1024u

struct ctl_relay {
    ctl *c;
    ctl_link *by_edge[RELAY_MAX_EDGES];
    uint16_t ids[RELAY_MAX_EDGES];
    size_t n;
    unsigned long long msgs, dgrams, drops;
};

static ctl_link *find(ctl_relay *r, uint16_t id)
{
    size_t i;
    for (i = 0; i < r->n; i++)
        if (r->ids[i] == id)
            return r->by_edge[i];
    return NULL;
}

int relay_accept(ctl_relay *r, ctl_link *l, const ctl_hello *h)
{
    size_t i;
    if (h->role != CTL_ROLE_EDGE || r->c->edge == NULL || !plane_dir_key_ok(r->c->edge, h->id, l->remote_key))
        return -1;
    for (i = 0; i < r->n; i++) {
        if (r->ids[i] == h->id) {
            ctl_link *old = r->by_edge[i];
            r->by_edge[i] = l;
            if (old != NULL && old != l) {
                old->user = NULL;
                link_close(old, "replaced");
            }
            l->user = r;
            return 0;
        }
    }
    if (r->n == RELAY_MAX_EDGES)
        return -1;
    r->ids[r->n] = h->id;
    r->by_edge[r->n++] = l;
    l->user = r;
    return 0;
}

void relay_on_down(ctl_relay *r, ctl_link *l)
{
    size_t i;
    for (i = 0; i < r->n; i++) {
        if (r->by_edge[i] == l) {
            r->n--;
            r->by_edge[i] = r->by_edge[r->n];
            r->ids[i] = r->ids[r->n];
            return;
        }
    }
}

void relay_on_msg(ctl_relay *r, ctl_link *l, const uint8_t *p, size_t n)
{
    cr rd;
    uint16_t dst;
    size_t m;
    const uint8_t *payload;
    ctl_link *to;
    buf *b = &r->c->mb;
    cr_init(&rd, p, n);
    if (cr_u8(&rd) != CT_RELAY)
        return;
    dst = (uint16_t)cr_u16(&rd);
    payload = cr_rest(&rd, &m);
    if (rd.err || payload == NULL || (to = find(r, dst)) == NULL || !to->up) {
        r->drops++;
        return;
    }
    buf_reset(b);
    cw_u8(b, CT_RELAY);
    cw_u16(b, l->hello.id);
    cw_fix(b, payload, m);
    if (link_send_buf(to, b) == 0)
        r->msgs++;
    else
        r->drops++;
}

void relay_on_dgram(ctl_relay *r, ctl_link *l, uint8_t type, const uint8_t *p, size_t n)
{
    uint8_t out[1200];
    ctl_link *to;
    uint16_t dst;
    if (type != CTD_RELAY || n < 3u || n > sizeof out) {
        r->drops++;
        return;
    }
    dst = (uint16_t)(p[0] << 8 | p[1]);
    to = find(r, dst);
    if (to == NULL || !to->up) {
        r->drops++;
        return;
    }
    memcpy(out, p, n);
    out[0] = (uint8_t)(l->hello.id >> 8);
    out[1] = (uint8_t)l->hello.id;
    if (link_dgram(to, CTD_RELAY, out, n) == 0)
        r->dgrams++;
    else
        r->drops++;
}

ctl_relay *relay_new(ctl *c)
{
    ctl_relay *r = calloc(1, sizeof *r);
    if (r == NULL)
        return NULL;
    r->c = c;
    return r;
}

void relay_free(ctl_relay *r) { free(r); }

void relay_stats(ctl_relay *r, ctl_stats *st)
{
    st->relayed_msgs = r->msgs;
    st->relayed_dgrams = r->dgrams;
    st->relay_drops = r->drops;
}
