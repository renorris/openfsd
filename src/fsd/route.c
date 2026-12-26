/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Delivery primitives. Same audiences as main's broadcast* helpers. */
#include "core/text.h"
#include "fsd/internal.h"
#include "text/server.h"

typedef struct {
    fsd_server *srv;
    const char *p;
    size_t n;
    unsigned long long count;
} deliver_ctx;

/* The registry has already matched the audience. */
static void deliver(session *from, session *to, void *vctx)
{
    deliver_ctx *c = vctx;
    (void)from;
    if (to->state == SESS_ONLINE) {
        sess_queue(c->srv, to, c->p, c->n);
        c->count++;
    }
}

static unsigned need_of(audience who)
{
    switch (who) {
    case TO_ALL: return 0;
    case TO_ATC: return REG_ATC;
    case TO_SUPERVISORS: return REG_SUPERVISOR;
    case TO_VELOCITY: return REG_VELOCITY;
    }
    return 0;
}

void route_ranged(fsd_server *srv, session *from, audience who, const char *p, size_t n)
{
    deliver_ctx c;
    c.srv = srv;
    c.p = p;
    c.n = n;
    c.count = 0;
    /* A peer's lines reach plaintext clients only: v2 sessions got the
     * message from the v2 server already. */
    registry_each_in_range(srv->reg, from, need_of(who) | (from->is_peer ? REG_REAL : 0u), deliver, &c);
    srv->st.relayed += c.count;
}

void route_ranged_tiers(fsd_server *srv, session *from, audience who, tier_query *tq, const char *p, size_t n)
{
    deliver_ctx c;
    c.srv = srv;
    c.p = p;
    c.n = n;
    c.count = 0;
    registry_each_in_range_tiers(srv->reg, from, need_of(who) | (from->is_peer ? REG_REAL : 0u), tq, deliver, &c);
    srv->st.relayed += c.count;
}

void route_all(fsd_server *srv, session *from, audience who, const char *p, size_t n)
{
    deliver_ctx c;
    c.srv = srv;
    c.p = p;
    c.n = n;
    c.count = 0;
    registry_each(srv->reg, from, need_of(who) | (from->is_peer ? REG_REAL : 0u), deliver, &c);
    srv->st.relayed += c.count;
}

void route_direct(fsd_server *srv, session *from, slice to, const char *p, size_t n)
{
    session *t = registry_find(srv->reg, to);
    if (t == NULL || t->state != SESS_ONLINE) {
        sess_error(from, FSD_ERR_NO_SUCH_CALLSIGN, "", TL(from->lang, server_fsd_error_no_such_callsign));
        return;
    }
    if (from->is_peer && t->is_peer)
        return; /* v2 to v2: delivered by the v2 server */
    srv->st.relayed++;
    sess_send(t, p, n);
}
