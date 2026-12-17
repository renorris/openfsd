/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Flight plans of plaintext pilots, kept by account and callsign through
 * the cfg.plans callbacks (the store's flight plans, as v2 sessions keep
 * theirs): written when filed or amended, attached again (and announced to
 * controllers as if just filed) when the account logs in with that callsign
 * within the relink window, refreshed while attached, and their window
 * restarted when the session ends. The FSD lines themselves are relayed as
 * before; only the stored copy is rate-limited (coalesced to at most
 * FSD_PLAN_WRITES_PER_S after a burst). v2 sessions' peers keep theirs in
 * the v2 server, not here. */
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/log.h"
#include "fsd/internal.h"
#include "proto/build.h"

#define PLAN_TEXT_MAX 1024 /* store_flightplan.plan */

enum { PJ_PUT, PJ_TOUCH, PJ_FIND };

typedef struct {
    job base; /* first */
    session *s;           /* loop thread only */
    const fsd_plans *cfg; /* the worker's view: immutable after start */
    int op;
    int cid;
    char callsign[CALLSIGN_MAX + 1];
    unsigned long long session_id;
    long long now, changed_ms;
    int rc;
    char plan[PLAN_TEXT_MAX];
} plan_job;

static long long unix_s(void) { return (long long)time(NULL); }

static int enabled(const session *s)
{
    return !s->is_peer && !s->is_atc && s->cid > 0 && s->srv->cfg.plans.put != NULL;
}

static void pj_run(job *j)
{
    plan_job *p = (plan_job *)j;
    const fsd_plans *c = p->cfg;
    switch (p->op) {
    case PJ_PUT:
        p->rc = c->put(c->ctx, p->cid, p->callsign, p->plan, p->session_id, p->now, p->changed_ms);
        if (p->rc != 0)
            log_warn("fsd: storing the flight plan of %s (cid %d) failed", p->callsign, p->cid);
        break;
    case PJ_TOUCH:
        p->rc = c->touch ? c->touch(c->ctx, p->cid, p->callsign, p->session_id, p->now) : 0;
        break;
    default:
        p->rc = c->find ? c->find(c->ctx, p->cid, p->callsign, p->now, p->plan, sizeof p->plan) : -1;
        break;
    }
}

static void plan_flush(session *s);

static void attach(session *s, const char *plan, const char *how)
{
    fsd_server *srv = s->srv;
    size_t n = strlen(plan);
    char *copy = malloc(n + 1u);
    if (copy == NULL)
        return;
    memcpy(copy, plan, n + 1u);
    s->flight_plan = copy;
    log_info("fsd: %s (cid %d): flight plan %s", s->callsign, s->cid, how);
    fsd_emit(srv, FSD_EVENT_UPDATE, s);
    /* As if just filed: every controller, plaintext and (through their
     * peers) v2. */
    buf_reset(&srv->scratch);
    fsd_build_flight_plan(&srv->scratch, slice_make(s->callsign, s->callsign_len), slice_cstr("*A"),
                          slice_cstr(copy));
    route_all(srv, s, TO_ATC, srv->scratch.p, srv->scratch.len);
}

static void pj_done(job *j)
{
    plan_job *p = (plan_job *)j;
    session *s = p->s;
    s->pending_jobs--;
    if (p->op == PJ_FIND) {
        s->plan_lookup = 0;
        /* Still online, and nothing filed meanwhile. */
        if (p->rc == 0 && !s->dead && s->state == SESS_ONLINE && s->flight_plan == NULL && !s->plan_ended) {
            attach(s, p->plan, "relinked");
            s->plan_touch_ms = 0; /* attached: written now, with this session */
        }
    } else {
        s->plan_busy = 0;
    }
    free(p);
    plan_flush(s);
}

static void submit(session *s, int op, unsigned long long session_id)
{
    fsd_server *srv = s->srv;
    plan_job *p = calloc(1, sizeof *p);
    size_t n;
    if (p == NULL)
        return;
    p->base.run = pj_run;
    p->base.done = pj_done;
    p->s = s;
    p->cfg = &srv->cfg.plans;
    p->op = op;
    p->cid = s->cid;
    memcpy(p->callsign, s->callsign, s->callsign_len);
    p->callsign[s->callsign_len] = '\0';
    p->session_id = session_id;
    p->now = unix_s();
    p->changed_ms = s->plan_changed_ms;
    if (op == PJ_PUT) {
        n = s->flight_plan ? strlen(s->flight_plan) : 0;
        if (n >= sizeof p->plan) {
            free(p); /* longer than the store keeps: not stored */
            return;
        }
        memcpy(p->plan, s->flight_plan ? s->flight_plan : "", n + 1u);
    }
    if (op == PJ_FIND)
        s->plan_lookup = 1;
    else
        s->plan_busy = 1;
    s->pending_jobs++;
    if (srv->w != NULL) {
        workers_submit(srv->w, &p->base);
    } else {
        pj_run(&p->base);
        pj_done(&p->base);
    }
}

static int take_token(session *s, long long now_ms)
{
    s->plan_tokens += (double)(now_ms - s->plan_t) * FSD_PLAN_WRITES_PER_S / 1000.0;
    if (s->plan_tokens > FSD_PLAN_WRITES_BURST)
        s->plan_tokens = FSD_PLAN_WRITES_BURST;
    s->plan_t = now_ms;
    if (s->plan_tokens < 1.0)
        return 0;
    s->plan_tokens -= 1.0;
    return 1;
}

/* Write what is due, one write at a time per session. */
static void plan_flush(session *s)
{
    long long now = loop_now_ms();
    if (s->plan_busy || s->srv->stopping)
        return;
    if (s->plan_dirty && s->flight_plan != NULL && (s->plan_ended || take_token(s, now))) {
        /* A put is activity too: the session's own while online, its end
         * once it has gone. */
        s->plan_dirty = 0;
        s->plan_touch_ms = now;
        if (s->plan_ended)
            s->plan_ended = 2; /* the put stands for the end as well */
        submit(s, PJ_PUT, s->id);
        return;
    }
    if (s->plan_ended == 1 && s->flight_plan != NULL) {
        s->plan_ended = 2; /* written once */
        submit(s, PJ_TOUCH, 0);
        return;
    }
    if (!s->plan_ended && !s->dead && s->flight_plan != NULL && s->srv->cfg.plans.refresh_ms > 0 &&
        (s->plan_touch_ms == 0 || now - s->plan_touch_ms >= s->srv->cfg.plans.refresh_ms)) {
        s->plan_touch_ms = now;
        submit(s, PJ_TOUCH, s->id);
    }
}

void plan_changed(session *s)
{
    long long t = unix_s() * 1000;
    if (!enabled(s))
        return;
    /* Later than its previous change, even within one second. */
    s->plan_changed_ms = t > s->plan_changed_ms ? t : s->plan_changed_ms + 1;
    s->plan_dirty = 1;
    plan_flush(s);
}

void plan_login(session *s)
{
    if (!enabled(s))
        return;
    s->plan_tokens = FSD_PLAN_WRITES_BURST;
    s->plan_t = loop_now_ms();
    s->plan_touch_ms = loop_now_ms();
    if (s->srv->cfg.plans.find != NULL)
        submit(s, PJ_FIND, s->id);
}

void plan_logout(session *s)
{
    if (!enabled(s) || s->plan_ended)
        return;
    s->plan_ended = 1;
    plan_flush(s);
}

void plan_tick(fsd_server *srv)
{
    session *s;
    if (srv->cfg.plans.put == NULL)
        return;
    for (s = srv->all; s; s = s->all_next)
        if (s->state == SESS_ONLINE && enabled(s))
            plan_flush(s);
}

int fsd_plan_attach(fsd_server *srv, uint64_t id, const char *plan)
{
    session *s = peer_ids_find(srv, id);
    char *old;
    if (s == NULL || s->is_peer || s->is_atc || s->state != SESS_ONLINE || s->dead)
        return -1;
    old = s->flight_plan;
    s->flight_plan = NULL;
    attach(s, plan, "attached (kept for its callsign)");
    if (s->flight_plan == NULL) {
        s->flight_plan = old;
        return -1;
    }
    free(old);
    plan_changed(s); /* stored as the pilot's own from now on */
    return 0;
}
