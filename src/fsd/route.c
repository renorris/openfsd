/* Delivery primitives. Same audiences as main's broadcast* helpers. */
#include "fsd/internal.h"

typedef struct {
    audience who;
    const char *p;
    size_t n;
} deliver_ctx;

static int wants(const session *to, audience who)
{
    if (to->state != SESS_ONLINE)
        return 0;
    switch (who) {
    case TO_ALL: return 1;
    case TO_ATC: return to->is_atc;
    case TO_SUPERVISORS: return to->rating >= FSD_RATING_SUPERVISOR;
    case TO_VELOCITY: return to->proto_rev >= FSD_PROTO_REV_VATSIM2022;
    }
    return 0;
}

static void deliver(session *from, session *to, void *vctx)
{
    deliver_ctx *c = vctx;
    (void)from;
    if (wants(to, c->who))
        sess_send(to, c->p, c->n);
}

void route_ranged(fsd_server *srv, session *from, audience who, const char *p, size_t n)
{
    deliver_ctx c;
    c.who = who;
    c.p = p;
    c.n = n;
    registry_each_in_range(srv->reg, from, deliver, &c);
}

void route_all(fsd_server *srv, session *from, audience who, const char *p, size_t n)
{
    deliver_ctx c;
    c.who = who;
    c.p = p;
    c.n = n;
    registry_each(srv->reg, from, deliver, &c);
}

void route_direct(fsd_server *srv, session *from, slice to, const char *p, size_t n)
{
    session *t = registry_find(srv->reg, to);
    if (t == NULL || t->state != SESS_ONLINE) {
        sess_error(from, FSD_ERR_NO_SUCH_CALLSIGN, "", "No such callsign");
        return;
    }
    sess_send(t, p, n);
}
