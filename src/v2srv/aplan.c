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
 * Kept in the store (via the core on an edge). Between servers (src/ctl),
 * every change goes to every
 * other edge (a FLIGHT_PLAN op 3 to ALL_ATC with a label is only ever one of
 * these); each edge keeps a copy, takes a copy with a higher revision (ties:
 * the higher writer), and the edge that made the latest change sends it
 * again every minute. A copy not refreshed for three minutes is forgotten.
 * Copies loaded from the store keep the original deadline, even if
 * the edge that made the change is gone. Two edges that made a plan
 * for one callsign at once keep the lower id. */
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
    int restored;            /* a copy with the original change time */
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

long long v2srv_kept_since(v2srv *v) { return v2s_unix_ms(v) - window_ms(v); }

typedef struct {
    v2s_job j;
    store *db;
    store_kept row;
} kept_job;

static void kept_run(v2s_job *j)
{
    kept_job *k = (kept_job *)j;
    if (store_kept_put(k->db, &k->row) < 0)
        log_warn("v2: storing kept flight plan %016llx failed", (unsigned long long)k->row.subject);
}

static void kept_done(v2s_job *j) { free(j); }

static void persist(v2srv *v, const v2s_aplan *a, int withdrawn)
{
    kept_job *k;
    if (a->len > STORE_KEPT_MAX || (k = calloc(1, sizeof *k)) == NULL) {
        log_warn("v2: cannot store kept flight plan for %s", a->label);
        return;
    }
    k->row.subject = (long long)a->id;
    k->row.revision = a->rev;
    k->row.writer_key = (long long)(a->writer ^ (1ull << 63));
    k->row.changed_ms = withdrawn ? v2s_unix_ms(v) : a->changed_ms;
    if (!withdrawn) {
        k->row.len = a->len;
        memcpy(k->row.data, a->msg, a->len);
    }
    if (v->cfg.hooks.kept_put != NULL) {
        v->cfg.hooks.kept_put(v->cfg.hooks.ud, &k->row);
        free(k);
    } else {
        k->db = v2s_db(v);
        k->j.run = kept_run;
        k->j.done = kept_done;
        v2s_submit(v, &k->j);
    }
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
    if (local) {
        v->ended_plans[v->next_ended++ % V2S_APLANS_MAX] = a->id;
        persist(v, a, 1);
    }
    v2s_fp_withdrawn(v, a->id, a->label, local);
    v2s_facdata_departed(v, a->id); /* records about the plan (its clearance, hold annotations) */
    destroy(v, a);
}

int v2s_aplan_put(v2srv *v, uint64_t from, slice label, const v2_plan *pl, int bridge, v2s_sess *via)
{
    v2s_aplan *a = by_label(v, label);
    int made = 0;
    long long now = v2s_unix_ms(v);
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
    a->restored = 0;
    persist(v, a, 0);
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

int v2s_aplan_lookup(void *ud, slice label, buf *fields, char code[5])
{
    v2srv *v = ud;
    v2s_aplan *a = by_label(v, label);
    v2_msg m;
    unsigned char used[4096 / 8];
    uint16_t c;
    if (a == NULL || load(a, &m) != 0 || fields_of(&m.u.fp.plan, fields) != 0)
        return -1;
    c = v2s_auto_codes_held(v, a->label, used);
    if (c > 07777u)
        memcpy(code, "0", 2);
    else {
        int i;
        for (i = 0; i < 4; i++)
            code[i] = (char)('0' + ((c >> (9 - 3 * i)) & 7u));
        code[4] = '\0';
    }
    return 0;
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

static void receive(v2srv *v, const v2_flight_plan *fp, int restored, long long changed_ms)
{
    v2s_aplan *a = by_id(v, fp->subject), *b = by_label(v, fp->label);
    long long now = v2s_wall_ms(v);
    v2_msg m;
    size_t i;
    if (!v2_label_valid(fp->label) || fp->subject == 0 || fp->revision == 0)
        return;
    if (a == NULL)
        for (i = 0; i < V2S_APLANS_MAX; i++)
            if (v->ended_plans[i] == fp->subject)
                return; /* a page or refresh sent before the withdrawal */
    if (a != NULL && !slice_eq_cstr(fp->label, a->label))
        return; /* an id names one callsign for good */
    if (b != NULL && b != a) {
        /* Two edges made a plan for this callsign at once: the lower id stays. */
        if (fp->subject > b->id)
            return;
        if (b->local)
            persist(v, b, 1);
        end(v, b, 0);
    }
    if (a != NULL && (fp->revision < a->rev || (fp->revision == a->rev && fp->from <= a->writer))) {
        if (fp->revision == a->rev && fp->from == a->writer && !a->local) {
            if (restored) {
                a->restored = 1;
                a->changed_ms = changed_ms;
            }
            a->due_ms = now + 3 * V2S_APLAN_REFRESH_MS;
        }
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
    a->changed_ms = changed_ms;
    a->local = 0;
    a->restored = restored;
    a->due_ms = now + 3 * V2S_APLAN_REFRESH_MS;
    to_controllers(v, &m);
    if (v->fsd != NULL && fsd_real_online(v->fsd) != 0) {
        uint64_t id;
        buf bfr;
        buf_init(&bfr, FSD_MAX_LINE);
        if (fields_of(&fp->plan, &bfr) == 0)
            fsd_plan_announce(v->fsd, fp->label, slice_cstr(bfr.p));
        buf_free(&bfr);
        if (fsd_id_of(v->fsd, fp->label, &id) == 0 && fsd_id_is_real(v->fsd, id))
            v2s_aplan_fsd_login(v, id);
    }
    /* The core's page may have crossed a login on this edge. */
    if (restored) {
        v2s_sess *s;
        for (s = v->all; s; s = s->all_next)
            if (v2s_online(s) && s->role == V2_ROLE_PILOT && slice_eq_cstr(fp->label, s->label)) {
                if (s->fp == NULL)
                    (void)v2s_aplan_attach(s);
                break;
            }
    }
}

void v2s_aplan_remote(v2srv *v, const v2_flight_plan *fp)
{
    receive(v, fp, 0, v2s_unix_ms(v));
}

void v2srv_kept_restore(v2srv *v, long long changed_ms, const uint8_t *p, size_t len)
{
    v2_msg m;
    if (changed_ms <= v2srv_kept_since(v) || len > STORE_KEPT_MAX ||
        v2_msg_decode(slice_make((const char *)p, len), &m) != V2_MSG_OK ||
        m.type != V2_MSG_FLIGHT_PLAN || m.u.fp.op != V2_FP_RESULT || m.u.fp.to.kind != V2_DEST_ALL_ATC)
        return;
    receive(v, &m.u.fp, 1, changed_ms);
}

/* At startup before the loop runs, like the sector cache. Edges receive
 * the same rows from the core on registration. */
void v2s_aplan_load(v2srv *v)
{
    store_kept *rows;
    long long after = 0;
    int i, n;
    if (v->cfg.hooks.kept_put != NULL)
        return;
    rows = calloc(32, sizeof *rows);
    if (rows == NULL)
        return;
    do {
        if (store_kept_list(v2s_db(v), v2srv_kept_since(v), after, rows, 32, &n) != 0) {
            log_warn("v2: loading kept flight plans failed");
            break;
        }
        for (i = 0; i < n; i++) {
            after = rows[i].subject;
            v2srv_kept_restore(v, rows[i].changed_ms, rows[i].data, rows[i].len);
        }
    } while (n == 32 && v->naplans < V2S_APLANS_MAX);
    free(rows);
}

void v2s_aplan_housekeep(v2srv *v)
{
    long long now = v2s_wall_ms(v), since = v2srv_kept_since(v);
    size_t i;
    attach_fsd(v);
    for (i = 0; i < v->naplans;) {
        v2s_aplan *a = v->aplans[i];
        if ((a->local || a->restored) && a->changed_ms <= since) {
            log_info("v2: the flight plan kept for %s expired", a->label);
            end(v, a, 1); /* the last one moved to i: look at it again */
            continue;
        }
        if (!a->local && (!a->restored || v->cfg.hooks.kept_put) && now >= a->due_ms) {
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
    v->ended_plans[v->next_ended++ % V2S_APLANS_MAX] = subject;
    if (a != NULL)
        destroy(v, a); /* its sessions here are told by the caller */
}
