/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: flight plans for aircraft that are not connected
 * (docs/v2-server.md#flight-plans).
 *
 * A controller may file a plan for a callsign nobody uses yet (a departure
 * that has not logged on, a plan prepared in advance): a v2 controller with
 * FLIGHT_PLAN op 2 (AMEND) naming the callsign in `label` (subject 0), a
 * plaintext controller with `$AM` to a callsign that is not online. The
 * server keeps the plan under a subject id of its own (allocated like a
 * session id, so it never names anyone else), delivers it to every
 * controller as a FLIGHT_PLAN op 3 to ALL_ATC carrying the label, and lets
 * controllers amend it the same way. When a pilot connects with that
 * callsign the plan becomes the pilot's own (filed anew to controllers, and
 * stored under the pilot's account), and the kept plan ends: sessions with
 * capability NAS get FLIGHT_PLAN op 4 (WITHDRAWN) for its subject id. A kept
 * plan nobody claims ends the same way after the relink window
 * (cfg.fp_relink_s) from its last change.
 *
 * Kept in memory. Between servers (src/ctl), every change goes to every
 * other edge (a FLIGHT_PLAN op 3 to ALL_ATC with a label is only ever one of
 * these); each edge keeps a copy, takes a copy with a higher revision (ties:
 * the higher writer), and the edge that made the latest change sends it
 * again every minute. A copy not refreshed for three minutes is forgotten.
 * Two edges that made a plan for one callsign at once keep the lower id. */
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "v2srv/internal.h"

struct v2s_aplan {
    uint64_t id;
    char label[V2_LABEL_MAX + 1];
    uint8_t *msg;            /* the FLIGHT_PLAN (op RESULT, to ALL_ATC, subject id, label) */
    size_t len;
    uint32_t rev;
    uint64_t writer;
    long long changed_ms;    /* unix ms of the last change: the relink window runs from it */
    long long due_ms;        /* local: next refresh to the edges; a copy: forgotten after */
    int local;               /* the latest change was made here */
};

static long long window_ms(const v2srv *v)
{
    return (long long)(v->cfg.fp_relink_s ? v->cfg.fp_relink_s : 86400u) * 1000;
}

static v2s_aplan *by_label(v2srv *v, slice label)
{
    size_t i;
    for (i = 0; i < v->naplans; i++)
        if (slice_eq_cstr(label, v->aplans[i]->label))
            return v->aplans[i];
    return NULL;
}

static v2s_aplan *by_id(v2srv *v, uint64_t id)
{
    size_t i;
    if (id == 0)
        return NULL;
    for (i = 0; i < v->naplans; i++)
        if (v->aplans[i]->id == id)
            return v->aplans[i];
    return NULL;
}

uint64_t v2s_aplan_id(v2srv *v, slice label)
{
    v2s_aplan *a = by_label(v, label);
    return a ? a->id : 0;
}

const char *v2s_aplan_label(v2srv *v, uint64_t id)
{
    v2s_aplan *a = by_id(v, id);
    return a ? a->label : NULL;
}

static v2s_aplan *create(v2srv *v, slice label, uint64_t id)
{
    v2s_aplan *a;
    if (v->naplans >= V2S_APLANS_MAX || label.n > V2_LABEL_MAX)
        return NULL;
    if (v->naplans == v->capaplans) {
        size_t nc = v->capaplans ? v->capaplans * 2u : 16u;
        v2s_aplan **p = realloc(v->aplans, nc * sizeof *p);
        if (p == NULL)
            return NULL;
        v->aplans = p;
        v->capaplans = nc;
    }
    if ((a = calloc(1, sizeof *a)) == NULL)
        return NULL;
    memcpy(a->label, label.p, label.n);
    a->label[label.n] = '\0';
    a->id = id;
    v->aplans[v->naplans++] = a;
    return a;
}

static void destroy(v2srv *v, v2s_aplan *a)
{
    size_t i;
    for (i = 0; i < v->naplans; i++)
        if (v->aplans[i] == a) {
            v->aplans[i] = v->aplans[--v->naplans];
            break;
        }
    free(a->msg);
    free(a);
}

static int keep(v2s_aplan *a, const v2_msg *m)
{
    buf b;
    uint8_t *copy;
    buf_init(&b, V2_MSG_MAX);
    if (v2_msg_encode(&b, m) != V2_MSG_OK || b.err || (copy = malloc(b.len)) == NULL) {
        buf_free(&b);
        return -1;
    }
    memcpy(copy, b.p, b.len);
    free(a->msg);
    a->msg = copy;
    a->len = b.len;
    buf_free(&b);
    return 0;
}

static int load(const v2s_aplan *a, v2_msg *m)
{
    return a->msg != NULL && v2_msg_decode(slice_make((const char *)a->msg, a->len), m) == V2_MSG_OK ? 0 : -1;
}

/* Every controller here (observers too: they read plans). */
static void to_controllers(v2srv *v, const v2_msg *m)
{
    v2s_sess *t;
    for (t = v->all; t; t = t->all_next)
        if (v2s_online(t) && t->role != V2_ROLE_PILOT)
            (void)v2s_send(t, m);
}

static void to_edges(v2srv *v, v2s_aplan *a)
{
    v2_msg m;
    a->due_ms = v2s_wall_ms(v) + V2S_APLAN_REFRESH_MS;
    if (v->cfg.hooks.broadcast != NULL && load(a, &m) == 0)
        v2s_remote_all(v, V2SRV_TO_ATC, &m);
}

/* The plan ends: sessions with capability NAS here (and, when the change
 * is this edge's, everywhere) learn its subject id is gone. */
static void end(v2srv *v, v2s_aplan *a, int local)
{
    v2s_fp_withdrawn(v, a->id, a->label, local);
    v2s_facdata_departed(v, a->id); /* records about the plan (its clearance, hold annotations) */
    destroy(v, a);
}

int v2s_aplan_put(v2srv *v, uint64_t from, slice label, const v2_plan *pl, int bridge, v2s_sess *via)
{
    v2s_aplan *a = by_label(v, label);
    int made = 0;
    long long now = v2s_wall_ms(v);
    v2_msg m;
    if (!v2_label_valid(label))
        return -1;
    if (a == NULL) {
        uint64_t id = 0;
        int tries;
        for (tries = 0; tries < 8 && (id == 0 || by_id(v, id) != NULL); tries++)
            id = v2s_new_session_id(v);
        if (id == 0 || by_id(v, id) != NULL || (a = create(v, label, id)) == NULL)
            return -1;
        made = 1;
    }
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_RESULT;
    m.u.fp.from = from;
    m.u.fp.to.kind = V2_DEST_ALL_ATC;
    m.u.fp.subject = a->id;
    m.u.fp.revision = a->rev + 1u;
    m.u.fp.plan = *pl;
    m.u.fp.label = slice_cstr(a->label);
    if (keep(a, &m) != 0) {
        if (made)
            destroy(v, a);
        return -1;
    }
    a->rev++;
    a->writer = from;
    a->changed_ms = now > a->changed_ms ? now : a->changed_ms + 1;
    a->local = 1;
    if (made)
        log_info("v2: a flight plan for %s (not connected) is kept as %016llx", a->label, (unsigned long long)a->id);
    to_controllers(v, &m);
    to_edges(v, a);
    if (bridge && via != NULL) {
        /* Plaintext controllers: an amendment from the controller who made it. */
        m.u.fp.op = V2_FP_AMEND;
        m.u.fp.from = via->id;
        v2s_bridge_send(via, &m);
    }
    return 0;
}

int v2s_aplan_attach(v2s_sess *s)
{
    v2srv *v = s->srv;
    v2s_aplan *a;
    v2_msg m;
    buf b;
    uint8_t *copy;
    if (s->role != V2_ROLE_PILOT || (a = by_label(v, slice_cstr(s->label))) == NULL || load(a, &m) != 0)
        return 0;
    m.u.fp.op = V2_FP_FILE;
    m.u.fp.from = s->id;
    m.u.fp.subject = s->id;
    m.u.fp.to.kind = V2_DEST_ALL_ATC;
    m.u.fp.revision = 1;
    m.u.fp.label = slice_cstr(s->label);
    buf_init(&b, V2_MSG_MAX);
    if (v2_msg_encode(&b, &m) != V2_MSG_OK || b.err || (copy = malloc(b.len)) == NULL) {
        buf_free(&b);
        return 0;
    }
    memcpy(copy, b.p, b.len);
    free(s->fp);
    s->fp = copy;
    s->fp_len = b.len;
    s->fp_rev = 1;
    buf_free(&b);
    s->fp_seq++; /* a stored plan looked up meanwhile is not attached over it */
    log_info("v2: %s (%016llx, cid %d): the flight plan kept for its callsign is attached", s->label,
             (unsigned long long)s->id, s->cid);
    v2s_fp_changed(s);
    if (s->cid > 0)
        v2s_fp_store(s);
    v2s_fp_announce(s);
    v2s_auto_plan_attached(v, a->id, s->id);
    end(v, a, 1);
    return 1;
}

void v2s_aplan_fsd_login(v2srv *v, uint64_t id)
{
    if (v->naplans == 0)
        return;
    if (v->naplan_fsd == v->capaplan_fsd) {
        size_t nc = v->capaplan_fsd ? v->capaplan_fsd * 2u : 16u;
        uint64_t *p = realloc(v->aplan_fsd, nc * sizeof *p);
        if (p == NULL)
            return;
        v->aplan_fsd = p;
        v->capaplan_fsd = nc;
    }
    v->aplan_fsd[v->naplan_fsd++] = id;
}

/* The $FP fields of a plan: rules:aircraft:...:remarks:route. */
static int fields_of(const v2_plan *pl, buf *b)
{
    const slice *f[15];
    size_t i;
    f[0] = &pl->rules;
    f[1] = &pl->aircraft;
    f[2] = &pl->tas;
    f[3] = &pl->dep;
    f[4] = &pl->dep_time;
    f[5] = &pl->act_dep_time;
    f[6] = &pl->alt;
    f[7] = &pl->dest;
    f[8] = &pl->hrs_enroute;
    f[9] = &pl->min_enroute;
    f[10] = &pl->hrs_fuel;
    f[11] = &pl->min_fuel;
    f[12] = &pl->alternate;
    f[13] = &pl->remarks;
    f[14] = &pl->route;
    for (i = 0; i < 15; i++) {
        if (i)
            buf_putc(b, ':');
        if (i < 14 && memchr(f[i]->p ? f[i]->p : "", ':', f[i]->n) != NULL)
            return -1; /* no FSD form */
        buf_put(b, f[i]->p, f[i]->n);
    }
    buf_putc(b, '\0');
    return b->err ? -1 : 0;
}

/* Plaintext pilots that came online since the last pass. */
static void attach_fsd(v2srv *v)
{
    size_t i;
    for (i = 0; i < v->naplan_fsd; i++) {
        fsd_online o;
        v2s_aplan *a;
        v2_msg m;
        buf b;
        if (v->fsd == NULL || fsd_find_id(v->fsd, v->aplan_fsd[i], &o) != 0 || o.v2 || o.is_atc ||
            (a = by_label(v, slice_cstr(o.callsign))) == NULL || load(a, &m) != 0)
            continue;
        buf_init(&b, FSD_MAX_LINE);
        if (fields_of(&m.u.fp.plan, &b) == 0 && fsd_plan_attach(v->fsd, v->aplan_fsd[i], b.p) == 0) {
            log_info("v2: %s (plaintext): the flight plan kept for its callsign is attached", a->label);
            v2s_auto_plan_attached(v, a->id, v->aplan_fsd[i]);
            end(v, a, 1);
        }
        buf_free(&b);
    }
    v->naplan_fsd = 0;
}

void v2s_aplan_each(v2srv *v, v2s_sess *s)
{
    size_t i;
    for (i = 0; i < v->naplans; i++) {
        v2_msg m;
        if (load(v->aplans[i], &m) != 0)
            continue;
        m.u.fp.to.kind = V2_DEST_SESSION;
        m.u.fp.to.session = s->id;
        (void)v2s_send(s, &m);
    }
}

void v2s_aplan_remote(v2srv *v, const v2_flight_plan *fp)
{
    v2s_aplan *a = by_id(v, fp->subject), *b = by_label(v, fp->label);
    long long now = v2s_wall_ms(v);
    v2_msg m;
    if (!v2_label_valid(fp->label) || fp->subject == 0)
        return;
    if (a != NULL && !slice_eq_cstr(fp->label, a->label))
        return; /* an id names one callsign for good */
    if (b != NULL && b != a) {
        /* Two edges made a plan for this callsign at once: the lower id stays. */
        if (fp->subject > b->id)
            return;
        end(v, b, 0);
    }
    if (a != NULL && (fp->revision < a->rev || (fp->revision == a->rev && fp->from <= a->writer))) {
        if (fp->revision == a->rev && !a->local)
            a->due_ms = now + 3 * V2S_APLAN_REFRESH_MS; /* the refresh of what it has */
        return;
    }
    if (a == NULL && (a = create(v, fp->label, fp->subject)) == NULL)
        return;
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp = *fp;
    m.u.fp.op = V2_FP_RESULT;
    m.u.fp.to.kind = V2_DEST_ALL_ATC;
    if (keep(a, &m) != 0) {
        if (a->rev == 0)
            destroy(v, a);
        return;
    }
    a->rev = fp->revision;
    a->writer = fp->from;
    a->changed_ms = now;
    a->local = 0;
    a->due_ms = now + 3 * V2S_APLAN_REFRESH_MS;
    to_controllers(v, &m);
}

void v2s_aplan_housekeep(v2srv *v)
{
    long long now = v2s_wall_ms(v);
    size_t i;
    attach_fsd(v);
    for (i = 0; i < v->naplans;) {
        v2s_aplan *a = v->aplans[i];
        if (a->local && now - a->changed_ms >= window_ms(v)) {
            log_info("v2: the flight plan kept for %s expired", a->label);
            end(v, a, 1); /* the last one moved to i: look at it again */
            continue;
        }
        if (!a->local && now >= a->due_ms) {
            end(v, a, 0); /* its edge is gone */
            continue;
        }
        if (a->local && now >= a->due_ms)
            to_edges(v, a);
        i++;
    }
}

void v2s_aplan_free(v2srv *v)
{
    while (v->naplans > 0)
        destroy(v, v->aplans[v->naplans - 1u]);
    free(v->aplans);
    v->aplans = NULL;
    v->capaplans = 0;
    free(v->aplan_fsd);
    v->aplan_fsd = NULL;
    v->naplan_fsd = v->capaplan_fsd = 0;
}

void v2s_fp_withdrawn(v2srv *v, uint64_t subject, const char *label, int local)
{
    v2s_sess *t;
    v2_msg m;
    if (subject == 0)
        return;
    v2_msg_init(&m, V2_MSG_FLIGHT_PLAN);
    m.u.fp.op = V2_FP_WITHDRAWN;
    m.u.fp.to.kind = V2_DEST_ALL_ATC;
    m.u.fp.subject = subject;
    if (label != NULL && v2_label_valid(slice_cstr(label)))
        m.u.fp.label = slice_cstr(label);
    for (t = v->all; t; t = t->all_next)
        if (v2s_online(t) && (t->client_caps & V2_CAP_NAS))
            (void)v2s_send(t, &m);
    if (local)
        v2s_remote_all(v, V2SRV_TO_NAS, &m);
}

int v2s_aplan_local_at(v2srv *v, size_t i) { return i < v->naplans && v->aplans[i]->local; }

int v2s_aplan_msg_at(v2srv *v, size_t i, v2_msg *m) { return i < v->naplans ? load(v->aplans[i], m) : -1; }

void v2s_aplan_withdrawn_remote(v2srv *v, uint64_t subject)
{
    v2s_aplan *a = by_id(v, subject);
    if (a != NULL)
        destroy(v, a); /* its sessions here are told by the caller */
}
