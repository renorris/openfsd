/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: facility automation (docs/v2-server.md#facility-automation).
 *
 * With facility data (facfiles.c), the server runs each terminal radar
 * facility's automation itself, for every controller whatever client they
 * use, and publishes the results as facility records with writer 0, which
 * NAS-family clients show as they are (record kinds and layouts:
 * atc/kinds.h, atc/nasrec.h). Each second, for every facility someone works
 * (or that still has records of its own):
 *   - conflict alerts: STARS_CA per pair of targets in conflict (one of them
 *     tracked in the facility), cleared after two clear passes;
 *   - approach spacing: STARS_ATPA per trailing track in an approach volume;
 *   - line numbers: STARS_LINE per flight on one of the facility's lists or
 *     tracked in it, the lowest free of 1..99, kept a while after it leaves
 *     them all and never reused meanwhile;
 *   - automatic scratchpads: once per associated flight, into an empty
 *     scratchpad, as the track's owner (else as whoever assigned its code);
 *   - coasting tracks: a tracked target that leaves the network coasts
 *     (STARS_COAST); when it comes back with its callsign squawking the
 *     assigned code, the server gives the new target's track to the owner
 *     and restores its code, scratchpads, temporary altitude and voice;
 *   - departures: a flight that lifts off near its departure airport has its
 *     plan activated, and its track goes to the position that auto-tracks the
 *     airport, else to the controller who assigned its code.
 * Giving a track is the server acting for that controller (v2s_atc_as): the
 * shared track changes as theirs and everyone is told as if they had sent
 * it, so it works for v2 and plaintext controllers alike.
 *
 * On a network of edges, one edge runs each ARTCC's facilities: the one
 * holding the lease "~auto/<ARTCC>" in the sector authority (the core's
 * store; its term fences a takeover). An edge renews it every few seconds
 * and stops writing a margin before it would lapse without an answer; a new
 * holder waits a moment for the records the old one wrote to arrive, then
 * carries on from them. Every edge that has the facility data keeps the
 * other edges' flight plans for it.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "atc/fields.h"
#include "atc/kinds.h"
#include "core/log.h"
#include "crypto/crypto.h"
#include "v2/fsdmap.h"
#include "v2srv/auto.h"

#define PASS_MS 1000
#define PASS_WRITES 64               /* records a facility's pass writes at most (the rest wait) */
#define CA_CLEAR_PASSES 2
#define COAST_LATE_MS 5000           /* a leaving target may still be seen this long elsewhere */
#define DEPART_NM 3.0                /* a departure is airborne this close to its airport */
#define LEASE_MS 20000               /* an edge's lease on an ARTCC's automation */
#define RENEW_MS 5000
#define MARGIN_MS 6000               /* it stops this long before the lease would lapse */
#define SETTLE_MS 3000               /* a new holder waits this long for the records */
#define LEASE_CID 2147483647         /* the owner of an automation lease (no account has it) */
#define PLAN_KEEP_MS 600000          /* a remote plan whose aircraft is gone is forgotten after */

v2s_auto *au_of(v2srv *v) { return v->fac != NULL ? v->fac->au : NULL; }
const v2s_fmodel *au_model(v2srv *v) { return v->fac != NULL ? v->fac->m : NULL; }

void au_cpy(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strlen(src) : 0;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

void au_cpy_slice(char *dst, size_t cap, slice s)
{
    size_t n = s.n < cap - 1u ? s.n : cap - 1u;
    if (n)
        memcpy(dst, s.p, n);
    dst[n] = '\0';
}

int au_grow(void **p, size_t *cap, size_t n, size_t size)
{
    void *q;
    size_t nc;
    if (n < *cap)
        return 0;
    nc = *cap ? *cap * 2u : 16u;
    q = realloc(*p, nc * size);
    if (q == NULL)
        return -1;
    *p = q;
    *cap = nc;
    return 0;
}

static uint32_t list_ms(const v2srv *v) { return v->cfg.stars_coast_list_ms ? v->cfg.stars_coast_list_ms : NAS_COAST_LIST_MS; }
static uint32_t keep_ms(const v2srv *v) { return v->cfg.stars_coast_keep_ms ? v->cfg.stars_coast_keep_ms : NAS_COAST_KEEP_MS; }
static uint32_t hold_ms(const v2srv *v) { return v->cfg.stars_line_hold_ms ? v->cfg.stars_line_hold_ms : NAS_LINE_HOLD_MS; }


/* ---- records ---------------------------------------------------------------------------------- */

int au_rec_get(v2srv *v, const char *fac, uint8_t kind, const char *key, slice *val)
{
    uint64_t w;
    slice s;
    return v2s_facdata_peek(v, fac, kind, key, &w, val ? val : &s) == 0;
}

int au_put_rec(v2s_auto *u, const char *fac, uint8_t kind, const char *key, uint64_t subject, const buf *b)
{
    uint64_t w;
    slice old;
    if (b->err)
        return -1;
    if (v2s_facdata_peek(u->v, fac, kind, key, &w, &old) == 0 && w == 0 && old.n == b->len &&
        (b->len == 0 || memcmp(old.p, b->p, b->len) == 0))
        return 0;
    if (u->budget <= 0)
        return -1;
    u->budget--;
    return v2s_facdata_server_put_s(u->v, fac, kind, key, subject, slice_make(b->p, b->len));
}

void au_del_rec(v2s_auto *u, const char *fac, uint8_t kind, const char *key)
{
    char f[V2S_FACID_MAX + 1], k[65];
    if (u->budget <= 0)
        return;
    u->budget--;
    au_cpy(f, sizeof f, fac);
    au_cpy(k, sizeof k, key);
    v2s_facdata_server_del(u->v, f, kind, k);
}


void au_keys_add(keys *s, const char *key)
{
    if (au_grow((void **)&s->k, &s->cap, s->n, sizeof *s->k) != 0)
        return;
    au_cpy(s->k[s->n++], 65, key);
}

void au_keys_of(v2s_auto *u, const char *fac, uint8_t kind, keys *s)
{
    v2s_frec_view r;
    size_t i;
    memset(s, 0, sizeof *s);
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++)
        if (r.kind == kind && strcmp(r.facility, fac) == 0)
            au_keys_add(s, r.key);
}

void au_keys_del(v2s_auto *u, const char *fac, uint8_t kind, keys *s)
{
    size_t i;
    for (i = 0; i < s->n; i++)
        au_del_rec(u, fac, kind, s->k[i]);
    free(s->k);
    memset(s, 0, sizeof *s);
}

/* A callsign's NAS_TRACK as NAS-family clients read it (every ARTCC's copy). */
int au_trk_get(v2srv *v, const char *artcc, const char *label, nas_trackrec *out)
{
    nas_trk_fold f;
    size_t i;
    v2s_frec_view r;
    nas_trk_fold_init(&f);
    for (i = 0; v2s_facdata_at(v, i, &r) == 0; i++) {
        nas_trackrec t;
        if (r.kind != NAS_FK_NAS_TRACK || strcmp(r.key, label) != 0 || nas_read_trackrec(r.value, &t) != 0)
            continue;
        nas_trk_fold_add(&f, &t, r.writer, artcc != NULL && strcmp(r.facility, artcc) == 0);
    }
    return nas_trk_fold_end(&f, out);
}

int au_trk_put(v2s_auto *u, const char *artcc, const char *label, uint64_t subject, nas_trackrec *r)
{
    nas_trackrec cur;
    int have = au_trk_get(u->v, artcc, label, &cur);
    buf b;
    int rc;
    nas_trk_stamp_hsf(have ? &cur : NULL, r, u->now);
    r->at_ms = u->now ? u->now : 1u;
    buf_init(&b, 1024);
    nas_put_trackrec(&b, r);
    rc = au_put_rec(u, artcc, NAS_FK_NAS_TRACK, label, subject, &b);
    buf_free(&b);
    return rc;
}

/* ---- who works what --------------------------------------------------------------------------- */

const au_pos *au_posrec_of(const v2s_auto *u, uint64_t s)
{
    size_t i;
    for (i = 0; i < u->npos; i++)
        if (u->pos[i].session == s)
            return &u->pos[i];
    return NULL;
}

const au_ctl *au_ctl_of(const v2s_auto *u, uint64_t s)
{
    size_t i;
    for (i = 0; i < u->nctl; i++)
        if (u->ctl[i].id == s)
            return &u->ctl[i];
    return NULL;
}

/* The position session s works in ARTCC a (for target: the one target is
 * owned on); hint: its callsign when it is not online here (a track's
 * owner label). NULL: none of a's. */
const nas_pos *au_pos_of(const v2s_auto *u, const nas_artcc *a, uint64_t s, uint64_t target, const char *hint)
{
    const au_pos *pr;
    const au_ctl *c;
    if (s == 0)
        return NULL;
    if ((pr = au_posrec_of(u, s)) != NULL) {
        const nas_pr_pos *pp = nas_posrec_owner_pos(&pr->r, target);
        const nas_pos *p = pp ? nas_artcc_position(a, pp->position) : NULL;
        return p != NULL && strcmp(a->fac[p->fac].id, pp->facility) == 0 ? p : NULL;
    }
    if ((c = au_ctl_of(u, s)) != NULL)
        return nas_artcc_by_callsign(a, c->callsign, c->freq_hz);
    return hint != NULL && hint[0] ? nas_artcc_by_callsign(a, hint, 0) : NULL;
}

int au_tcp_of(const nas_artcc *a, const nas_pos *p)
{
    return a != NULL && p != NULL && p->has_stars ? nas_artcc_tcp_index(a, p->tcp) : -1;
}

static uint32_t freq_hz_of(uint32_t khz) { return khz != 0 && khz != 199998u ? khz * 1000u : 0u; }

static void ctl_add(v2s_auto *u, uint64_t id, const char *cs, uint32_t freq_hz, int controls)
{
    au_ctl *c;
    if (au_grow((void **)&u->ctl, &u->capctl, u->nctl, sizeof *u->ctl) != 0)
        return;
    c = &u->ctl[u->nctl++];
    c->id = id;
    au_cpy(c->callsign, sizeof c->callsign, cs);
    c->freq_hz = freq_hz;
    c->controls = controls;
}

static void fsd_ctl(void *ctx, const fsd_online *o)
{
    v2s_auto *u = ctx;
    uint32_t khz = 0;
    const char *f = o->frequency ? o->frequency : "";
    size_t i;
    if (o->v2 || !o->is_atc)
        return;
    /* "128.550" */
    for (i = 0; f[i]; i++)
        if (f[i] >= '0' && f[i] <= '9')
            khz = khz * 10u + (uint32_t)(f[i] - '0');
    ctl_add(u, o->id, o->callsign, freq_hz_of(khz), o->facility > 0);
}

/* Every controller online anywhere (here, on another edge, plaintext). */
void au_gather_ctls(v2s_auto *u)
{
    v2srv *v = u->v;
    v2s_sess *s;
    uint32_t i, cap = world_cap(v->wd);
    u->nctl = 0;
    for (s = v->all; s; s = s->all_next)
        if (v2s_online(s) && s->role != V2_ROLE_PILOT)
            ctl_add(u, s->id, s->label, s->nfreq ? freq_hz_of(s->freq_khz[0]) : 0u,
                    s->role == V2_ROLE_ATC && s->facility > 0);
    if (v->fsd != NULL)
        fsd_each_online(v->fsd, fsd_ctl, u);
    if (v->cfg.hooks.remote_atc == NULL)
        return;
    for (i = 0; i < cap; i++) {
        const world_ent *x = world_get(v->wd, i);
        uint8_t fac = 0, nf = 0;
        uint32_t range = 0, f[V2_MAX_FREQS];
        if (x == NULL || !(x->flags & WE_REMOTE) || x->info.kind == V2_ROLE_PILOT || x->info.kind == 0)
            continue;
        if (!v->cfg.hooks.remote_atc(v->cfg.hooks.ud, x->session, &fac, &range, &nf, f))
            nf = 0;
        ctl_add(u, x->session, x->info.label, nf ? freq_hz_of(f[0]) : 0u, x->info.kind == V2_ROLE_ATC && fac > 0);
    }
}

/* POSITION records (NAS-family clients say which positions they work). */
void au_gather_pos(v2s_auto *u)
{
    v2s_frec_view r;
    size_t i;
    u->npos = 0;
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++) {
        au_pos *p;
        if (r.kind != NAS_FK_POSITION || r.subject == 0 || r.writer != r.subject)
            continue;
        if (au_grow((void **)&u->pos, &u->cappos, u->npos, sizeof *u->pos) != 0)
            return;
        p = &u->pos[u->npos];
        if (nas_read_posrec(r.value, &p->r) != 0)
            continue;
        p->session = r.subject;
        au_cpy(p->artcc, sizeof p->artcc, r.facility);
        u->npos++;
    }
}

/* ---- flight plans ----------------------------------------------------------------------------- */

static void plan_free_all(v2s_auto *u)
{
    size_t i;
    for (i = 0; i < u->npl; i++) {
        free(u->pl[i].route);
        free(u->pl[i].remarks);
    }
    u->npl = 0;
}

static void plan_add(v2s_auto *u, const v2_msg *m, const char *label, uint64_t subject)
{
    const v2_plan *p = &m->u.fp.plan;
    au_plan *x;
    size_t i;
    if (label == NULL || label[0] == '\0')
        return;
    for (i = 0; i < u->npl; i++)
        if (strcmp(u->pl[i].label, label) == 0)
            return; /* the first source wins */
    if (au_grow((void **)&u->pl, &u->cappl, u->npl, sizeof *u->pl) != 0)
        return;
    x = &u->pl[u->npl];
    memset(x, 0, sizeof *x);
    if ((x->route = malloc(p->route.n + 1u)) == NULL)
        return;
    if ((x->remarks = malloc(p->remarks.n + 1u)) == NULL) {
        free(x->route);
        return;
    }
    au_cpy_slice(x->route, p->route.n + 1u, p->route);
    au_cpy_slice(x->remarks, p->remarks.n + 1u, p->remarks);
    au_cpy(x->label, sizeof x->label, label);
    x->subject = subject;
    x->from = m->u.fp.from;
    au_cpy_slice(x->etd, sizeof x->etd, p->dep_time);
    au_cpy_slice(x->tas, sizeof x->tas, p->tas);
    {
        /* what a printed strip shows of it: an amendment changes this */
        const slice f[9] = {p->rules, p->aircraft, p->dep, p->dest, p->alt, p->route, p->remarks, p->dep_time, p->tas};
        sha256_ctx h;
        size_t k;
        sha256_init(&h);
        for (k = 0; k < 9; k++) {
            uint8_t len[2];
            len[0] = (uint8_t)(f[k].n >> 8);
            len[1] = (uint8_t)f[k].n;
            sha256_update(&h, len, 2);
            if (f[k].n)
                sha256_update(&h, f[k].p, f[k].n);
        }
        sha256_final(&h, x->digest);
    }
    au_cpy_slice(x->rules, sizeof x->rules, p->rules);
    au_cpy_slice(x->aircraft, sizeof x->aircraft, p->aircraft);
    au_cpy_slice(x->dep, sizeof x->dep, p->dep);
    au_cpy_slice(x->dest, sizeof x->dest, p->dest);
    au_cpy_slice(x->alt, sizeof x->alt, p->alt);
    u->npl++;
}

static void fsd_plan(void *ctx, const fsd_online *o)
{
    v2s_auto *u = ctx;
    v2_resolver r;
    v2_fsdmap map;
    v2_fsd_result res;
    buf line;
    if (o->v2 || o->is_atc || o->flight_plan == NULL)
        return;
    buf_init(&line, FSD_MAX_LINE + 64u);
    buf_puts(&line, "$FP");
    buf_puts(&line, o->callsign);
    buf_puts(&line, ":*A:");
    buf_puts(&line, o->flight_plan);
    memset(&r, 0, sizeof r);
    v2s_fsd_resolver(u->v, &r);
    v2_fsdmap_init(&map, &r, NULL);
    if (!line.err && v2_fsd_to_v2(&map, slice_make(line.p, line.len), &res) == V2_FSD_MSG &&
        res.msg.type == V2_MSG_FLIGHT_PLAN)
        plan_add(u, &res.msg, o->callsign, o->id);
    buf_free(&line);
}

static void gather_plans(v2s_auto *u)
{
    v2srv *v = u->v;
    v2s_sess *s;
    size_t i;
    plan_free_all(u);
    for (s = v->all; s; s = s->all_next) {
        v2_msg m;
        if (s->state == VS_ONLINE && s->role == V2_ROLE_PILOT && s->fp != NULL &&
            v2_msg_decode(slice_make((const char *)s->fp, s->fp_len), &m) == V2_MSG_OK)
            plan_add(u, &m, s->label, s->id);
    }
    if (v->fsd != NULL)
        fsd_each_online(v->fsd, fsd_plan, u);
    for (i = 0; i < u->nrp; i++) {
        v2_msg m;
        char label[V2_LABEL_MAX + 1];
        if (v2_msg_decode(slice_make((const char *)u->rp[i].msg, u->rp[i].len), &m) != V2_MSG_OK)
            continue;
        au_cpy_slice(label, sizeof label, m.u.fp.label);
        if (label[0] == '\0')
            v2s_label_of(v, m.u.fp.subject, label, sizeof label);
        plan_add(u, &m, label, m.u.fp.subject);
    }
    for (i = 0; i < v->naplans; i++) {
        v2_msg m;
        char label[V2_LABEL_MAX + 1];
        if (v2s_aplan_msg_at(v, i, &m) != 0)
            continue;
        au_cpy_slice(label, sizeof label, m.u.fp.label);
        plan_add(u, &m, label, m.u.fp.subject);
    }
}

const au_plan *au_plan_by_label(const v2s_auto *u, const char *label)
{
    size_t i;
    for (i = 0; i < u->npl; i++)
        if (strcmp(u->pl[i].label, label) == 0)
            return &u->pl[i];
    return NULL;
}

void v2s_auto_plan_remote(v2srv *v, const v2_msg *m, const uint8_t *p, size_t n)
{
    v2s_auto *u = au_of(v);
    au_rplan *x = NULL;
    size_t i;
    uint64_t subject = m->u.fp.subject;
    if (u == NULL || subject == 0 || v2s_find(v, subject) != NULL)
        return;
    for (i = 0; i < u->nrp; i++)
        if (u->rp[i].subject == subject)
            x = &u->rp[i];
    if (m->u.fp.op == V2_FP_WITHDRAWN) {
        if (x != NULL) {
            free(x->msg);
            *x = u->rp[--u->nrp];
        }
        return;
    }
    if (x == NULL) {
        if (au_grow((void **)&u->rp, &u->caprp, u->nrp, sizeof *u->rp) != 0)
            return;
        x = &u->rp[u->nrp++];
        memset(x, 0, sizeof *x);
        x->subject = subject;
    }
    free(x->msg);
    x->msg = malloc(n ? n : 1u);
    x->len = x->msg ? n : 0;
    if (x->msg)
        memcpy(x->msg, p, n);
    x->seen_ms = v2s_wall_ms(v);
}

static void rplans_expire(v2s_auto *u)
{
    long long now = v2s_wall_ms(u->v);
    size_t i;
    for (i = 0; i < u->nrp;) {
        uint32_t slot = u->v->cfg.hooks.remote_slot ? u->v->cfg.hooks.remote_slot(u->v->cfg.hooks.ud, u->rp[i].subject)
                                                     : WORLD_NONE;
        if (slot != WORLD_NONE)
            u->rp[i].seen_ms = now;
        if (now - u->rp[i].seen_ms > PLAN_KEEP_MS) {
            free(u->rp[i].msg);
            u->rp[i] = u->rp[--u->nrp];
        } else {
            i++;
        }
    }
}

/* ---- targets ------------------------------------------------------------------------------------ */

static void gather_targets(v2s_auto *u)
{
    v2srv *v = u->v;
    uint32_t i, cap = world_cap(v->wd);
    u->ntg = 0;
    for (i = 0; i < cap; i++) {
        const world_ent *x = world_get(v->wd, i);
        const v2_motion *m;
        v2_pose p;
        au_tgt *t;
        double gs;
        if (x == NULL || (x->info.kind != V2_ROLE_PILOT && x->info.kind != 0) || x->info.label[0] == '\0' ||
            (m = world_latest(v->wd, i)) == NULL)
            continue;
        if (au_grow((void **)&u->tg, &u->captg, u->ntg, sizeof *u->tg) != 0)
            return;
        t = &u->tg[u->ntg++];
        memset(t, 0, sizeof *t);
        t->id = x->session;
        t->slot = i;
        au_cpy(t->label, sizeof t->label, x->info.label);
        nas_hex64(t->tid, x->session);
        v2_model(m, u->now, &p);
        t->t.lat = au_lat_deg(p.lat);
        t->t.lon = au_lon_deg(p.lon);
        t->modec = m->disc.xpdr_mode != V2_XPDR_STANDBY;
        t->squawk = m->disc.xpdr_code;
        t->t.has_alt = t->modec;
        t->t.alt_ft = (int)lround((double)p.alt / 30.48);
        gs = sqrt((double)p.vn * (double)p.vn + (double)p.ve * (double)p.ve) / AU_CMS_PER_KT;
        t->t.gs_kt = gs;
        /* a target barely moving has no ground track: its heading stands in */
        t->t.trk_deg = gs >= 1.0 ? atan2((double)p.ve, (double)p.vn) * (180.0 / AU_PI) : (double)p.hdg * (360.0 / 65536.0);
        if (t->t.trk_deg < 0.0)
            t->t.trk_deg += 360.0;
        t->t.vs_fpm = (int)lround((double)p.vu * 60.0 / 30.48);
        t->alt_cm = p.alt;
        t->hdg = (double)p.hdg * (360.0 / 65536.0);
        au_cpy(t->aircraft, sizeof t->aircraft, x->info.aircraft);
        t->ground = (m->flags & V2_MF_ON_GROUND) != 0;
        t->tracked = v2s_track_view(v, t->id, &t->k);
        t->owner_ti = -1;
        t->plan = au_plan_by_label(u, t->label);
    }
}

au_tgt *au_tgt_by_id(v2s_auto *u, uint64_t id)
{
    size_t i;
    for (i = 0; i < u->ntg; i++)
        if (u->tg[i].id == id)
            return &u->tg[i];
    return NULL;
}

au_tgt *au_tgt_by_tid(v2s_auto *u, const char *tid)
{
    size_t i;
    for (i = 0; i < u->ntg; i++)
        if (strcmp(u->tg[i].tid, tid) == 0)
            return &u->tg[i];
    return NULL;
}

au_tgt *au_tgt_by_label(v2s_auto *u, const char *label)
{
    size_t i;
    for (i = 0; i < u->ntg; i++)
        if (strcmp(u->tg[i].label, label) == 0)
            return &u->tg[i];
    return NULL;
}

int au_owned(const au_tgt *t) { return t->tracked && t->k.owner != 0; }

int au_associated(const au_tgt *t)
{
    return t->plan != NULL && t->tracked && nas_auto_associated(t->modec, t->squawk, t->k.beacon, t->label, t->label);
}

static void owners_for(v2s_auto *u, const nas_artcc *a)
{
    size_t i;
    for (i = 0; i < u->ntg; i++) {
        au_tgt *t = &u->tg[i];
        t->owner_ti = au_owned(t) ? au_tcp_of(a, au_pos_of(u, a, t->k.owner, t->id, t->k.owner_label)) : -1;
    }
}

int au_owned_in(const nas_artcc *a, const au_tgt *t, int sf)
{
    return t->owner_ti >= 0 && (size_t)t->owner_ti < a->ntcp && a->tcp[t->owner_ti].fac == sf;
}

/* ---- conflict alerts -------------------------------------------------------------------------------- */

static size_t stca_zones(const v2s_fmodel *md, const nas_artcc *a, int sf, nas_stca_zone **out)
{
    const nas_fac *f = &a->fac[sf];
    nas_stca_zone *z = NULL;
    size_t n = 0, cap = 0, i, k;
    *out = NULL;
    for (i = 0; i < f->niapt; i++) {
        const nas_airport *ap = nas_navdata_airport(&md->nav, a->ids[f->iapt0 + i]);
        if (ap == NULL || ap->icao[0] == '\0')
            continue;
        for (k = 0; k < ap->nrw; k++) {
            const nas_runway *rw = &md->nav.rw[ap->rw0 + k];
            if (!rw->has_start)
                continue;
            if (au_grow((void **)&z, &cap, n, sizeof *z) != 0)
                break;
            z[n].lat = rw->start.lat;
            z[n].lon = rw->start.lon;
            z[n].course_deg = rw->true_heading;
            z[n].elev_ft = (int)lround(ap->elevation_ft);
            n++;
        }
    }
    *out = z;
    return n;
}

static int in_zones(const nas_stca_zone *z, size_t nz, const nas_auto_trk *t)
{
    size_t i;
    for (i = 0; i < nz; i++)
        if (nas_stca_in_zone(&z[i], t))
            return 1;
    return 0;
}

au_ca *au_ca_count(v2s_auto *u, uint8_t kind, const char *fac, const char *key, int add)
{
    size_t i;
    for (i = 0; i < u->nca; i++)
        if (u->ca[i].kind == kind && strcmp(u->ca[i].key, key) == 0 && strcmp(u->ca[i].fac, fac) == 0)
            return &u->ca[i];
    if (!add || au_grow((void **)&u->ca, &u->capca, u->nca, sizeof *u->ca) != 0)
        return NULL;
    memset(&u->ca[u->nca], 0, sizeof u->ca[0]);
    u->ca[u->nca].kind = kind;
    au_cpy(u->ca[u->nca].key, sizeof u->ca[0].key, key);
    au_cpy(u->ca[u->nca].fac, sizeof u->ca[0].fac, fac);
    return &u->ca[u->nca++];
}

void au_ca_forget(v2s_auto *u, au_ca *c) { *c = u->ca[--u->nca]; }

static void stca_pass(v2s_auto *u, const nas_artcc *a, int sf)
{
    const v2s_fmodel *md = au_model(u->v);
    const char *fac = a->fac[sf].id;
    nas_stca_zone *z;
    size_t nz = stca_zones(md, a, sf, &z), i, j;
    unsigned char *skip = calloc(u->ntg ? u->ntg : 1u, 1);
    keys found, gone;
    v2s_frec_view r;
    memset(&found, 0, sizeof found);
    memset(&gone, 0, sizeof gone);
    if (skip == NULL) {
        free(z);
        return;
    }
    for (i = 0; i < u->ntg; i++) {
        nas_trackrec tr;
        const au_tgt *t = &u->tg[i];
        skip[i] = (unsigned char)(!t->t.has_alt || t->ground || in_zones(z, nz, &t->t) ||
                                  (au_trk_get(u->v, a->id, t->label, &tr) && tr.ca_off));
    }
    for (i = 0; i < u->ntg; i++) {
        if (skip[i])
            continue;
        for (j = i + 1u; j < u->ntg; j++) {
            const au_tgt *p = &u->tg[i], *q = &u->tg[j];
            const au_tgt *lo = strcmp(p->tid, q->tid) < 0 ? p : q, *hi = lo == p ? q : p;
            char key[40];
            buf b;
            nas_carec cr;
            slice old;
            au_ca *c;
            if (skip[j] || !(au_owned_in(a, p, sf) || au_owned_in(a, q, sf)) || !nas_stca_conflict(&p->t, &q->t))
                continue;
            nas_cat(key, sizeof key, lo->tid, "/", hi->tid, (const char *)NULL);
            au_keys_add(&found, key);
            if ((c = au_ca_count(u, NAS_FK_STARS_CA, fac, key, 0)) != NULL)
                au_ca_forget(u, c);
            if (au_rec_get(u->v, fac, NAS_FK_STARS_CA, key, &old) && nas_read_carec(old, &cr) == 0)
                continue; /* already up */
            memset(&cr, 0, sizeof cr);
            au_cpy(cr.a, sizeof cr.a, lo->tid);
            au_cpy(cr.b, sizeof cr.b, hi->tid);
            cr.since_ms = u->now;
            buf_init(&b, 128);
            nas_put_carec(&b, &cr);
            if (au_put_rec(u, fac, NAS_FK_STARS_CA, key, lo->id, &b) == 0)
                log_info("v2 automation: %s: conflict alert %s / %s", fac, p->label, q->label);
            buf_free(&b);
        }
    }
    /* pairs no longer in conflict: gone after CA_CLEAR_PASSES clear passes */
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++) {
        au_ca *c;
        size_t k;
        if (r.kind != NAS_FK_STARS_CA || strcmp(r.facility, fac) != 0)
            continue;
        for (k = 0; k < found.n && strcmp(found.k[k], r.key) != 0; k++)
            ;
        if (k < found.n)
            continue;
        c = au_ca_count(u, NAS_FK_STARS_CA, fac, r.key, 1);
        if (c == NULL || ++c->clear >= CA_CLEAR_PASSES) {
            if (c != NULL)
                au_ca_forget(u, c);
            au_keys_add(&gone, r.key);
        }
    }
    au_keys_del(u, fac, NAS_FK_STARS_CA, &gone);
    for (i = 0; i < u->nca;) {
        slice old;
        if (u->ca[i].kind == NAS_FK_STARS_CA && strcmp(u->ca[i].fac, fac) == 0 &&
            !au_rec_get(u->v, fac, NAS_FK_STARS_CA, u->ca[i].key, &old))
            au_ca_forget(u, &u->ca[i]);
        else
            i++;
    }
    free(found.k);
    free(skip);
    free(z);
}

/* ---- ATPA ------------------------------------------------------------------------------------------- */

static double angle_diff(double x, double y)
{
    double d = fmod(x - y, 360.0);
    if (d < 0.0)
        d += 360.0;
    return d > 180.0 ? 360.0 - d : d;
}

/* A volume's course (true): the runway of its airport at its threshold,
 * else the one whose heading is nearest the magnetic heading (within 30
 * degrees), else the magnetic heading. */
static double atpa_course(const v2s_fmodel *md, const nas_atpa_vol *v)
{
    const nas_airport *ap = nas_navdata_airport(&md->nav, v->airport);
    double best = -1.0, bd = 31.0;
    size_t k;
    for (k = 0; ap != NULL && k < ap->nrw; k++) {
        const nas_runway *rw = &md->nav.rw[ap->rw0 + k];
        if (rw->has_start && nas_geo_nm(rw->start.lat, rw->start.lon, v->thr.lat, v->thr.lon) < 0.5 &&
            angle_diff(rw->true_heading, (double)v->mag_hdg) < 45.0)
            return rw->true_heading;
        if (angle_diff(rw->true_heading, (double)v->mag_hdg) < bd) {
            bd = angle_diff(rw->true_heading, (double)v->mag_hdg);
            best = rw->true_heading;
        }
    }
    return best >= 0.0 ? best : (double)(v->mag_hdg % 360);
}

static int sp_is(const char *sp, const char *entry) { return sp[0] && strcmp(sp, entry) == 0; }

/* 1 excluded, 2 ineligible, 0 neither. */
static int atpa_sp(const nas_artcc *a, const nas_atpa_vol *v, const au_tgt *t, const nas_trackrec *r)
{
    size_t k;
    int out = 0;
    if (!t->tracked)
        return 0;
    for (k = 0; k < v->nsp; k++) {
        const nas_atpa_sp *s = &a->atpasp[v->sp0 + k];
        const char *sp = s->sp2 ? t->k.sp2 : nas_sp1_visible(t->k.sp, r);
        if (!sp_is(sp, s->entry))
            continue;
        if (!s->ineligible)
            return 1;
        out = 2;
    }
    return out;
}

static void wake_of(const v2s_fmodel *md, const au_tgt *t, nas_wake *w)
{
    memset(w, 0, sizeof *w);
    if (t->plan != NULL) {
        char type[8];
        const nas_actype *x;
        nas_actype_of(t->plan->aircraft, type);
        w->b757 = strcmp(type, "B752") == 0 || strcmp(type, "B753") == 0;
        if ((x = nas_acdata_find(&md->ac, t->plan->aircraft)) != NULL) {
            w->cwt = x->cwt;
            w->weight = x->weight;
            if (w->weight == 0) /* the ICAO category, where the FAA class is not known */
                w->weight = x->wtc == 'J' ? 'J' : x->wtc == 'H' ? 'H' : x->wtc == 'M' ? 'L' : x->wtc == 'L' ? 'S' : 0;
        }
    }
}

static int by_dist(const void *x, const void *y)
{
    const au_tgt *p = *(const au_tgt *const *)x, *q = *(const au_tgt *const *)y;
    if (p->dist != q->dist)
        return p->dist < q->dist ? -1 : 1;
    return strcmp(p->tid, q->tid);
}

static void atpa_pass(v2s_auto *u, const nas_artcc *a, int sf)
{
    const v2s_fmodel *md = au_model(u->v);
    const char *fac = a->fac[sf].id;
    unsigned char *done = calloc(u->ntg ? u->ntg : 1u, 1);
    au_tgt **in = calloc(u->ntg ? u->ntg : 1u, sizeof *in);
    size_t vi, i;
    keys gone;
    v2s_frec_view r;
    memset(&gone, 0, sizeof gone);
    if (done == NULL || in == NULL) {
        free(done);
        free(in);
        return;
    }
    for (vi = 0; vi < a->natpa; vi++) {
        const nas_atpa_vol *v = &a->atpa[vi];
        nas_atpa_geom g;
        size_t n = 0;
        unsigned char *inel;
        if (v->fac != sf)
            continue;
        g.lat = v->thr.lat;
        g.lon = v->thr.lon;
        g.course_deg = atpa_course(md, v);
        g.length_nm = v->length_nm;
        g.left_nm = (double)v->width_l_ft / AU_FT_PER_NM;
        g.right_nm = (double)v->width_r_ft / AU_FT_PER_NM;
        g.floor_ft = v->floor_ft;
        g.ceiling_ft = v->ceiling_ft;
        g.max_dev = v->max_dev;
        for (i = 0; i < u->ntg; i++) {
            au_tgt *t = &u->tg[i];
            nas_trackrec tr;
            size_t k;
            int ex = 0;
            if (t->ground || (t->dist = nas_atpa_inside(&g, &t->t)) < 0.0)
                continue;
            (void)au_trk_get(u->v, a->id, t->label, &tr);
            if (atpa_sp(a, v, t, &tr) == 1)
                continue;
            for (k = 0; k < v->nex && t->owner_ti >= 0; k++)
                ex |= strcmp(a->ids[v->ex0 + k], a->tcp[t->owner_ti].id) == 0;
            if (ex)
                continue;
            in[n++] = t;
        }
        if (n < 2)
            continue;
        qsort(in, n, sizeof *in, by_dist);
        if ((inel = calloc(n, 1)) == NULL)
            continue;
        for (i = 0; i < n; i++) {
            nas_trackrec tr;
            (void)au_trk_get(u->v, a->id, in[i]->label, &tr);
            inel[i] = (unsigned char)(atpa_sp(a, v, in[i], &tr) == 2);
        }
        for (i = 1; i < n; i++) {
            au_tgt *f = in[i], *l = in[i - 1u];
            nas_wake wf, wl;
            nas_atparec ar;
            double req;
            buf b;
            size_t idx = (size_t)(f - u->tg);
            if (inel[i] || done[idx] || !au_owned(f))
                continue;
            done[idx] = 1;
            wake_of(md, f, &wf);
            wake_of(md, l, &wl);
            req = nas_atpa_required(a->fac[sf].recat, &wl, &wf, v->rs_on && v->rs_nm > 0.0 && f->dist <= v->rs_nm);
            memset(&ar, 0, sizeof ar);
            au_cpy(ar.lead, sizeof ar.lead, l->tid);
            ar.sep10 = (uint16_t)lround(req * 10.0);
            ar.status = (uint8_t)nas_atpa_status(&f->t, &l->t, req);
            au_cpy(ar.volume, sizeof ar.volume, v->id);
            buf_init(&b, 128);
            nas_put_atparec(&b, &ar);
            (void)au_put_rec(u, fac, NAS_FK_STARS_ATPA, f->tid, f->id, &b);
            buf_free(&b);
        }
        free(inel);
    }
    /* trailing tracks no longer: their records go */
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++) {
        size_t k;
        if (r.kind != NAS_FK_STARS_ATPA || strcmp(r.facility, fac) != 0)
            continue;
        for (k = 0; k < u->ntg && !(done[k] && strcmp(u->tg[k].tid, r.key) == 0); k++)
            ;
        if (k == u->ntg)
            au_keys_add(&gone, r.key);
    }
    au_keys_del(u, fac, NAS_FK_STARS_ATPA, &gone);
    free(done);
    free(in);
}

/* ---- line numbers -------------------------------------------------------------------------------------- */

typedef struct {
    char (*aid)[16];
    size_t n, cap;
} aid_set;

static void aid_add(aid_set *s, const char *aid)
{
    size_t i;
    if (aid == NULL || aid[0] == '\0' || strlen(aid) >= 16u)
        return;
    for (i = 0; i < s->n; i++)
        if (strcmp(s->aid[i], aid) == 0)
            return;
    if (au_grow((void **)&s->aid, &s->cap, s->n, sizeof *s->aid) != 0)
        return;
    au_cpy(s->aid[s->n++], 16, aid);
}

static int aid_has(const aid_set *s, const char *aid)
{
    size_t i;
    for (i = 0; i < s->n; i++)
        if (strcmp(s->aid[i], aid) == 0)
            return 1;
    return 0;
}

int au_same_airport(const v2s_fmodel *md, const char *x, const char *y) { return nas_navdata_same_airport(&md->nav, x, y); }

/* Is an airport one of the SSA airports of facility sf? */
static int ssa_airport(const v2s_fmodel *md, const nas_artcc *a, int sf, const char *id)
{
    size_t i, k;
    for (i = 0; id[0] && i < a->narea; i++)
        if (a->area[i].fac == sf)
            for (k = 0; k < a->area[i].nssa; k++)
                if (au_same_airport(md, a->ids[a->area[i].ssa0 + k], id))
                    return 1;
    return 0;
}

/* Is a target near a tower list's airport it is bound for? */
static int tower_listed(const v2s_fmodel *md, const nas_artcc *a, int sf, const au_tgt *t, const char *dest)
{
    size_t i;
    int k;
    for (i = 0; dest[0] && i < a->narea; i++) {
        if (a->area[i].fac != sf)
            continue;
        for (k = 0; k < a->area[i].ntwr; k++) {
            const nas_airport *ap;
            if (!au_same_airport(md, a->area[i].twr_apt[k], dest) ||
                (ap = nas_navdata_airport(&md->nav, a->area[i].twr_apt[k])) == NULL || !ap->has_loc)
                continue;
            if (nas_geo_nm(t->t.lat, t->t.lon, ap->loc.lat, ap->loc.lon) <= (double)a->area[i].twr_range[k])
                return 1;
        }
    }
    return 0;
}

int au_network_vfr(const au_plan *p) { return p->rules[0] == 'V' || p->rules[0] == 'v'; }

/* Is a plan active (airborne, or activated: NAS_TRACK act_dep)? */
int au_plan_activated(v2s_auto *u, const char *artcc, const au_tgt *t, const au_plan *p)
{
    nas_trackrec r;
    if (t != NULL && !t->ground)
        return 1;
    return au_trk_get(u->v, artcc, p->label, &r) && r.act_dep[0] && au_same_airport(au_model(u->v), r.act_dep, p->dep);
}

/* The flights on any list of facility sf, or tracked in it. */
static void line_members(v2s_auto *u, const nas_artcc *a, int sf, aid_set *m)
{
    const v2s_fmodel *md = au_model(u->v);
    const char *fac = a->fac[sf].id;
    size_t i;
    v2s_frec_view r;
    /* tracked in the facility, and arrivals near a tower list's airport */
    for (i = 0; i < u->ntg; i++) {
        const au_tgt *t = &u->tg[i];
        if (au_owned_in(a, t, sf))
            aid_add(m, t->label);
        if (t->plan != NULL && tower_listed(md, a, sf, t, t->plan->dest))
            aid_add(m, t->label);
    }
    /* the TAB and VFR lists: plans departing an SSA airport, not tracked */
    for (i = 0; i < u->npl; i++) {
        const au_plan *p = &u->pl[i];
        const au_tgt *t = au_tgt_by_label(u, p->label);
        if ((t != NULL && au_owned(t)) || au_network_vfr(p) || !ssa_airport(md, a, sf, p->dep))
            continue;
        if (!au_plan_activated(u, a->id, t, p)) {
            aid_add(m, p->label); /* TAB */
            continue;
        }
        if (strncmp(p->alt, "VFR", 3) == 0 && t != NULL && t->tracked && t->k.beacon <= 07777u)
            aid_add(m, p->label); /* VFR: a target with a code */
    }
    /* coasting tracks and coordination list entries */
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++) {
        const char *slash;
        nas_coastrec c;
        if (strcmp(r.facility, fac) != 0)
            continue;
        if (r.kind == NAS_FK_STARS_COAST && nas_read_coastrec(r.value, &c) == 0)
            aid_add(m, c.aid);
        else if (r.kind == NAS_FK_STARS_COORD && (slash = strchr(r.key, '/')) != NULL && slash[1] != '#')
            aid_add(m, slash + 1);
    }
}

typedef struct {
    char key[65];
    nas_linerec l;
} line_ent;

static void line_pass(v2s_auto *u, const nas_artcc *a, int sf)
{
    const char *fac = a->fac[sf].id;
    aid_set m;
    line_ent *v = NULL;
    size_t n = 0, cap = 0, i, j;
    unsigned char used[NAS_LINE_MAX + 1];
    uint32_t now = u->now;
    v2s_frec_view r;
    memset(&m, 0, sizeof m);
    memset(used, 0, sizeof used);
    line_members(u, a, sf, &m);
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++) {
        if (r.kind != NAS_FK_STARS_LINE || strcmp(r.facility, fac) != 0)
            continue;
        if (au_grow((void **)&v, &cap, n, sizeof *v) != 0)
            break;
        if (nas_read_linerec(r.value, &v[n].l) == 0) {
            au_cpy(v[n].key, sizeof v[n].key, r.key);
            n++;
        }
    }
    /* a number two flights hold (written by two engines of an older
     * release, or across a handover): the older keeps it */
    for (i = 0; i < n; i++)
        for (j = 0; j < n; j++) {
            int older;
            if (i == j || v[i].l.number != v[j].l.number)
                continue;
            older = nas_ms_after(v[i].l.at_ms, v[j].l.at_ms) ? 0
                    : v[i].l.at_ms != v[j].l.at_ms         ? 1
                                                           : strcmp(v[i].key, v[j].key) < 0;
            if (!older)
                v[i].l.number = 0; /* given again below */
        }
    for (i = 0; i < n; i++)
        if (v[i].l.number)
            used[v[i].l.number] = 1;
    for (i = 0; i < n; i++) {
        int member = aid_has(&m, v[i].key);
        nas_linerec l = v[i].l;
        buf b;
        if (!member && l.free_ms != 0 && (uint32_t)(now - l.free_ms) >= hold_ms(u->v)) {
            au_del_rec(u, fac, NAS_FK_STARS_LINE, v[i].key);
            continue;
        }
        if (l.number == 0) {
            l.number = (uint8_t)nas_line_alloc(used);
            if (l.number == 0)
                continue;
            used[l.number] = 1;
            l.at_ms = now;
        }
        if (member)
            l.free_ms = 0;
        else if (l.free_ms == 0)
            l.free_ms = now ? now : 1u;
        buf_init(&b, 64);
        nas_put_linerec(&b, &l);
        (void)au_put_rec(u, fac, NAS_FK_STARS_LINE, v[i].key, 0, &b);
        buf_free(&b);
    }
    /* flights that have none yet */
    for (i = 0; i < m.n && u->budget > 0; i++) {
        nas_linerec l;
        buf b;
        slice old;
        if (au_rec_get(u->v, fac, NAS_FK_STARS_LINE, m.aid[i], &old))
            continue;
        memset(&l, 0, sizeof l);
        l.number = (uint8_t)nas_line_alloc(used);
        if (l.number == 0)
            break; /* all 99 in use */
        used[l.number] = 1;
        l.at_ms = now ? now : 1u;
        buf_init(&b, 64);
        nas_put_linerec(&b, &l);
        if (au_put_rec(u, fac, NAS_FK_STARS_LINE, m.aid[i], 0, &b) == 0)
            log_info("v2 automation: %s: line number %d for %s", fac, l.number, m.aid[i]);
        buf_free(&b);
    }
    free(v);
    free(m.aid);
}

/* ---- scratchpad rules --------------------------------------------------------------------------------- */

/* Does rule apply to a departure from dep (its airports; none listed: the
 * facility's internal airports)? */
static int rule_airport(const v2s_fmodel *md, const nas_artcc *a, const nas_sp_rule *r, int sf, const char *dep)
{
    size_t k;
    if (r->napt == 0) {
        for (k = 0; k < a->fac[sf].niapt; k++)
            if (au_same_airport(md, a->ids[a->fac[sf].iapt0 + k], dep))
                return 1;
        return 0;
    }
    for (k = 0; k < r->napt; k++)
        if (au_same_airport(md, a->ids[r->apt0 + k], dep))
            return 1;
    return 0;
}

/* Who the server writes a flight's data as: its owner, else whoever
 * assigned its code (0: nobody it can act for). */
uint64_t au_acting_for(const v2s_auto *u, const au_tgt *t)
{
    const au_ctl *c;
    if (t->k.owner != 0 && (c = au_ctl_of(u, t->k.owner)) != NULL && c->controls)
        return t->k.owner;
    if (t->k.beacon_by != 0 && (c = au_ctl_of(u, t->k.beacon_by)) != NULL && c->controls)
        return t->k.beacon_by;
    return 0;
}

static void sprule_one(v2s_auto *u, const nas_artcc *a, int sf, const au_tgt *t)
{
    const v2s_fmodel *md = au_model(u->v);
    nas_trackrec r;
    int which, change = 0, cruise;
    uint64_t as;
    if (!au_associated(t))
        return;
    cruise = nas_cruise_100ft(t->plan->alt);
    (void)au_trk_get(u->v, a->id, t->label, &r);
    as = au_acting_for(u, t);
    for (which = 0; which < 2; which++) {
        size_t k;
        int any = 0;
        const nas_sp_rule *hit = NULL;
        if (r.sprules & (1u << which))
            continue;
        for (k = 0; k < a->nsprule; k++) {
            const nas_sp_rule *x = &a->sprule[k];
            if (x->fac != sf || x->secondary != which || !rule_airport(md, a, x, sf, t->plan->dep))
                continue;
            any = 1;
            if (hit == NULL && nas_sprule_match(x, t->plan->route, cruise))
                hit = x;
        }
        if (!any)
            continue; /* no rule for this airport: nothing to apply, now or later */
        if (u->budget <= 1)
            return;
        if (hit != NULL) {
            char text[16];
            const char *cur = which ? t->k.sp2 : nas_sp1_visible(t->k.sp, &r);
            nas_sprule_text(hit, cruise, text, sizeof text);
            if (cur[0] == '\0' && text[0]) {
                if (as == 0)
                    continue; /* nobody to write it as yet: again when someone has it */
                u->budget--;
                if (v2s_atc_as(u->v, as, which ? V2_ATC_SCRATCHPAD2 : V2_ATC_SCRATCHPAD, t->id, text) != 0)
                    continue;
                log_info("v2 automation: %s: scratchpad %d %s for %s (rule)", a->fac[sf].id, which + 1, text, t->label);
            }
        }
        r.sprules = (uint8_t)(r.sprules | (1u << which));
        change = 1;
    }
    if (change)
        (void)au_trk_put(u, a->id, t->label, t->id, &r);
}

/* ---- coasting tracks ---------------------------------------------------------------------------------- */

void au_code_text(uint16_t code, char out[8])
{
    (void)nas_dec(out, 8, (long long)(((code >> 9) & 7u) * 1000u + ((code >> 6) & 7u) * 100u + ((code >> 3) & 7u) * 10u +
                                      (code & 7u)),
                  4);
}

/* The new target's track to the coasting track's owner, with what it had. */
static int recorrelate(v2s_auto *u, const nas_coastrec *c, au_tgt *t)
{
    char buf8[8];
    if (v2s_atc_as(u->v, c->owner, V2_ATC_INIT_TRACK, t->id, NULL) != 0)
        return -1;
    if (!t->tracked || t->k.beacon != c->code) {
        au_code_text(c->code, buf8);
        (void)v2s_atc_as(u->v, c->owner, V2_ATC_BEACON, t->id, buf8);
    }
    if (c->sp1[0] && !(t->tracked && t->k.sp[0]))
        (void)v2s_atc_as(u->v, c->owner, V2_ATC_SCRATCHPAD, t->id, c->sp1);
    if (c->sp2[0] && !(t->tracked && t->k.sp2[0]))
        (void)v2s_atc_as(u->v, c->owner, V2_ATC_SCRATCHPAD2, t->id, c->sp2);
    if (c->temp_alt > 0 && !(t->tracked && t->k.temp_alt > 0)) {
        char ft[12];
        (void)nas_dec(ft, sizeof ft, (long long)c->temp_alt * 100, 0);
        (void)v2s_atc_as(u->v, c->owner, V2_ATC_TEMP_ALT, t->id, ft);
    }
    if (c->voice[0] && !(t->tracked && t->k.voice[0]))
        (void)v2s_atc_as(u->v, c->owner, V2_ATC_VOICE_TYPE, t->id, c->voice);
    log_info("v2 automation: %s re-correlated with its coasting track (for %s)", t->label, c->owner_label);
    return 0;
}

/* A target in view with this callsign that someone tracks, other than the
 * coasting track's own. */
static int tracked_live(v2s_auto *u, const char *aid, const char *tid)
{
    const au_tgt *t = au_tgt_by_label(u, aid);
    return t != NULL && strcmp(t->tid, tid) != 0 && au_owned(t);
}

static void coast_pass(v2s_auto *u, const nas_artcc *a, int sf)
{
    const char *fac = a->fac[sf].id;
    keys gone;
    size_t i;
    v2s_frec_view r;
    memset(&gone, 0, sizeof gone);
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++) {
        nas_coastrec c;
        au_tgt *same, *back;
        if (r.kind != NAS_FK_STARS_COAST || strcmp(r.facility, fac) != 0 || nas_read_coastrec(r.value, &c) != 0)
            continue;
        same = au_tgt_by_tid(u, r.key);
        /* over; taken back under another track; or its own target is back
         * (a resumed session, not the leaving one seen late) */
        if (nas_coast_phase(c.start_ms, u->now, c.list_ms ? c.list_ms : list_ms(u->v),
                            c.keep_ms ? c.keep_ms : keep_ms(u->v)) == 0 ||
            tracked_live(u, c.aid, r.key) || (same != NULL && (int32_t)(u->now - c.start_ms) >= COAST_LATE_MS)) {
            au_keys_add(&gone, r.key);
            continue;
        }
        /* the target back under a new session, squawking the code assigned:
         * its owner has it again */
        back = au_tgt_by_label(u, c.aid);
        if (back == NULL || back == same || c.code > 07777u ||
            !nas_auto_associated(back->modec, back->squawk, c.code, back->label, c.aid))
            continue;
        if (au_owned(back) && back->k.owner != c.owner)
            continue; /* someone else has it: tracked_live ends the coast next pass */
        if (u->budget <= 0)
            break;
        if (!(au_owned(back) && back->k.owner == c.owner)) {
            const au_ctl *k = au_ctl_of(u, c.owner);
            if (k == NULL || !k->controls)
                continue; /* the owner is away (it may resume): the coast runs on */
            if (recorrelate(u, &c, back) != 0)
                continue;
            u->budget--;
        }
        au_keys_add(&gone, r.key);
    }
    au_keys_del(u, fac, NAS_FK_STARS_COAST, &gone);
}

/* ---- coordination lists ------------------------------------------------------------------------- */

/* Entries of flights radar has acquired (tracked, the plan active) go, but
 * not from a persistent list; entries of lists the facility does not have
 * go too. */
static void coord_pass(v2s_auto *u, const nas_artcc *a, int sf)
{
    const char *fac = a->fac[sf].id;
    keys gone;
    size_t i;
    v2s_frec_view r;
    memset(&gone, 0, sizeof gone);
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++) {
        const char *slash;
        const nas_slist *l;
        char list[8];
        const au_tgt *t;
        if (r.kind != NAS_FK_STARS_COORD || strcmp(r.facility, fac) != 0 || (slash = strchr(r.key, '/')) == NULL ||
            slash[1] == '#' || (size_t)(slash - r.key) >= sizeof list)
            continue;
        memcpy(list, r.key, (size_t)(slash - r.key));
        list[slash - r.key] = '\0';
        l = nas_artcc_list(a, sf, list);
        if (l != NULL && l->persistent)
            continue;
        t = au_tgt_by_label(u, slash + 1);
        if (l != NULL &&
            !(t != NULL && au_owned(t) &&
              (!t->ground || (t->plan != NULL && au_plan_activated(u, a->id, t, t->plan)))))
            continue;
        au_keys_add(&gone, r.key);
    }
    au_keys_del(u, fac, NAS_FK_STARS_COORD, &gone);
}

/* ---- positions left ------------------------------------------------------------------------------------ */

static int rec_works(const nas_posrec *r, const char *position)
{
    uint8_t k;
    for (k = 0; k < r->npos; k++)
        if (au_pos_works(&r->pos[k]) && strcmp(r->pos[k].position, position) == 0)
            return 1;
    return 0;
}

/* The lowest session but `not` whose record works position (0 none). */
static uint64_t lowest_on(const v2s_auto *u, const char *artcc, const char *position, uint64_t not)
{
    uint64_t best = 0;
    size_t i;
    for (i = 0; i < u->npos; i++) {
        const au_pos *x = &u->pos[i];
        if (x->session != not && strcmp(x->artcc, artcc) == 0 && x->r.active && x->r.role != NAS_ROLE_OBSERVER &&
            rec_works(&x->r, position) && (best == 0 || x->session < best))
            best = x->session;
    }
    return best;
}

void v2s_auto_position(v2srv *v, const char *artcc, uint64_t session, slice old, slice now)
{
    v2s_auto *u = au_of(v);
    nas_posrec *was, *is;
    uint8_t i, k;
    if (u == NULL || au_model(v) == NULL || session == 0 || !au_runs_artcc(u, artcc))
        return;
    was = malloc(sizeof *was);
    is = malloc(sizeof *is);
    if (was == NULL || is == NULL || nas_read_posrec(old, was) != 0 || nas_read_posrec(now, is) != 0) {
        free(was);
        free(is);
        return;
    }
    u->now = v2s_now_ms(v);
    au_gather_pos(u);
    au_gather_ctls(u);
    for (i = 0; i < was->npos; i++) {
        const nas_pr_pos *p = &was->pos[i];
        uint64_t taker;
        if (!au_pos_works(p) || rec_works(is, p->position) ||
            (taker = lowest_on(u, artcc, p->position, session)) == 0)
            continue;
        log_info("v2 automation: %s: %s left %s; its tracks there go to %016llx", artcc, was->callsign, p->position,
                 (unsigned long long)taker);
        if (p->primary) {
            /* every track the session owns but those on its secondaries */
            uint32_t cap = world_cap(v->wd), s;
            for (s = 0; s < cap; s++) {
                const world_ent *x = world_get(v->wd, s);
                v2s_track_info t;
                int on_sec = 0;
                uint8_t q, w;
                if (x == NULL || x->info.kind == V2_ROLE_ATC || !v2s_track_view(v, x->session, &t) ||
                    t.owner != session)
                    continue;
                for (q = 1; q < was->npos && !on_sec; q++)
                    for (w = 0; w < was->pos[q].ntrk; w++)
                        on_sec |= was->pos[q].trk[w] == x->session;
                if (!on_sec)
                    (void)v2s_atc_as(v, taker, V2_ATC_INIT_TRACK, x->session, NULL);
            }
        } else {
            for (k = 0; k < p->ntrk; k++) {
                v2s_track_info t;
                if (v2s_track_view(v, p->trk[k], &t) && t.owner == session)
                    (void)v2s_atc_as(v, taker, V2_ATC_INIT_TRACK, p->trk[k], NULL);
            }
        }
    }
    free(was);
    free(is);
}

/* ---- track changes ----------------------------------------------------------------------------------- */

void v2s_auto_track(v2srv *v, uint64_t target, uint64_t writer, const v2s_track_info *before,
                    const v2s_track_info *after)
{
    v2s_auto *u = au_of(v);
    if (u == NULL || au_model(v) == NULL)
        return;
    au_track_changed(u, target, writer, before, after);
}

uint32_t au_assigned_ft(const au_tgt *t)
{
    nas_alt pa;
    if (t->tracked && t->k.final_alt > 0)
        return t->k.final_alt;
    if (t->plan == NULL)
        return 0;
    nas_alt_parse(t->plan->alt, &pa);
    return pa.has_alt && !pa.has_low ? (uint32_t)pa.alt * 100u : 0u;
}

/* ---- departures ----------------------------------------------------------------------------------------- */

int au_pos_works(const nas_pr_pos *p) { return p->primary || p->active; }

/* The session that auto-tracks a departure from dep in ARTCC a (0:
 * nobody): a controller working a position whose AUTOTRACK record names it
 * (the lowest session, as every client would pick). */
static uint64_t autotracker(v2s_auto *u, const nas_artcc *a, const char *dep)
{
    const v2s_fmodel *md = au_model(u->v);
    uint64_t best = 0;
    size_t i, j;
    v2s_frec_view r;
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++) {
        nas_autorec ar;
        uint8_t k;
        int hit = 0;
        if (r.kind != NAS_FK_AUTOTRACK || strcmp(r.facility, a->id) != 0 || nas_read_autorec(r.value, &ar) != 0)
            continue;
        for (k = 0; k < ar.n && !hit; k++)
            hit = au_same_airport(md, ar.apt[k], dep);
        if (!hit)
            continue;
        for (j = 0; j < u->npos; j++) {
            const au_pos *x = &u->pos[j];
            const au_ctl *c = au_ctl_of(u, x->session);
            uint8_t q;
            if (strcmp(x->artcc, a->id) != 0 || !x->r.active || x->r.role == NAS_ROLE_OBSERVER || c == NULL)
                continue;
            for (q = 0; q < x->r.npos; q++)
                if (au_pos_works(&x->r.pos[q]) && strcmp(x->r.pos[q].position, r.key) == 0 &&
                    (best == 0 || x->session < best))
                    best = x->session;
        }
    }
    return best;
}

static int artcc_has_airport(const v2s_fmodel *md, const nas_artcc *a, const char *dep)
{
    size_t f, k;
    for (f = 0; f < a->nfac; f++)
        for (k = 0; k < a->fac[f].niapt; k++)
            if (au_same_airport(md, a->ids[a->fac[f].iapt0 + k], dep))
                return 1;
    return 0;
}

static void plan_activate(v2s_auto *u, const nas_artcc *a, const au_tgt *t)
{
    nas_trackrec r;
    const char *dep = t->plan->dep;
    (void)au_trk_get(u->v, a->id, t->label, &r);
    if (r.act_dep[0] && au_same_airport(au_model(u->v), r.act_dep, dep))
        return;
    au_cpy(r.act_dep, sizeof r.act_dep, dep[0] ? dep : "?");
    (void)au_trk_put(u, a->id, t->label, t->id, &r);
}

/* A flight lifted off: its plan activates; an auto-tracker takes it, else
 * the controller who assigned its code (an associated departure). */
static void departed(v2s_auto *u, const nas_artcc *a, au_tgt *t)
{
    const v2s_fmodel *md = au_model(u->v);
    const nas_airport *ap;
    uint64_t who;
    if (t->plan == NULL || t->plan->dep[0] == '\0')
        return;
    ap = nas_navdata_airport(&md->nav, t->plan->dep);
    if (ap != NULL && ap->has_loc && nas_geo_nm(t->t.lat, t->t.lon, ap->loc.lat, ap->loc.lon) > DEPART_NM)
        return; /* airborne away from its airport: not this departure */
    who = autotracker(u, a, t->plan->dep);
    if (who == 0 && !artcc_has_airport(md, a, t->plan->dep))
        return; /* not this ARTCC's departure */
    plan_activate(u, a, t);
    if (au_owned(t))
        return;
    if (who != 0) {
        if (v2s_atc_as(u->v, who, V2_ATC_INIT_TRACK, t->id, NULL) == 0)
            log_info("v2 automation: %s: auto-tracked %s departing %s", a->id, t->label, t->plan->dep);
        return;
    }
    if (t->tracked && t->k.beacon_by != 0 &&
        nas_departure_acquirer(0, 1, nas_auto_associated(t->modec, t->squawk, t->k.beacon, t->label, t->label)) == 2) {
        const au_ctl *c = au_ctl_of(u, t->k.beacon_by);
        if (c != NULL && c->controls && v2s_atc_as(u->v, t->k.beacon_by, V2_ATC_INIT_TRACK, t->id, NULL) == 0)
            log_info("v2 automation: %s: %s acquired %s departing %s (its code)", a->id, c->callsign, t->label,
                     t->plan->dep);
    }
}

static au_seen *seen_of(v2s_auto *u, uint64_t id, int add)
{
    size_t i;
    for (i = 0; i < u->nseen; i++)
        if (u->seen[i].id == id)
            return &u->seen[i];
    if (!add || au_grow((void **)&u->seen, &u->capseen, u->nseen, sizeof *u->seen) != 0)
        return NULL;
    memset(&u->seen[u->nseen], 0, sizeof u->seen[0]);
    u->seen[u->nseen].id = id;
    u->seen[u->nseen].airborne = 0xff; /* not seen yet */
    return &u->seen[u->nseen++];
}

/* ---- facilities run here --------------------------------------------------------------------------------- */

au_lease *au_lease_of(v2s_auto *u, const char *artcc)
{
    size_t i;
    for (i = 0; i < u->nls; i++)
        if (strcmp(u->ls[i].id, artcc) == 0)
            return &u->ls[i];
    return NULL;
}

int au_runs_artcc(v2s_auto *u, const char *artcc)
{
    const au_lease *l;
    if (!u->lease_mode)
        return 1;
    l = au_lease_of(u, artcc);
    return l != NULL && l->held && v2s_wall_ms(u->v) >= l->settle_ms && v2s_wall_ms(u->v) < l->until_ms;
}

/* Is STARS facility sf of a worked (or does it still have records of its own)? */
static int facility_active(v2s_auto *u, const nas_artcc *a, int sf)
{
    const char *fac = a->fac[sf].id;
    size_t i;
    v2s_frec_view r;
    for (i = 0; i < u->nctl; i++) {
        const nas_pos *p;
        if (!u->ctl[i].controls)
            continue;
        p = au_pos_of(u, a, u->ctl[i].id, 0, NULL);
        if (p != NULL && p->has_stars && nas_artcc_stars_facility(a, p->fac) == sf)
            return 1;
    }
    for (i = 0; i < u->npos; i++) {
        uint8_t k;
        for (k = 0; k < u->pos[i].r.npos; k++)
            if (au_pos_works(&u->pos[i].r.pos[k]) && strcmp(u->pos[i].r.pos[k].radar_facility, fac) == 0)
                return 1;
    }
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++)
        if (r.kind >= NAS_FK_STARS_LINE && r.kind <= NAS_FK_STARS_ATPA && strcmp(r.facility, fac) == 0)
            return 1;
    return 0;
}

static void run_artcc(v2s_auto *u, const nas_artcc *a)
{
    size_t f, i;
    u->budget = PASS_WRITES;
    au_eram_run(u, a);
    u->budget = PASS_WRITES;
    au_tower_run(u, a);
    u->budget = PASS_WRITES;
    au_strips_run(u, a);
    owners_for(u, a);
    for (f = 0; f < a->nfac; f++) {
        int sf = (int)f;
        if (!a->fac[f].stars || !facility_active(u, a, sf))
            continue;
        u->budget = PASS_WRITES;
        coast_pass(u, a, sf);
        stca_pass(u, a, sf);
        atpa_pass(u, a, sf);
        for (i = 0; i < u->ntg && u->budget > 1; i++)
            sprule_one(u, a, sf, &u->tg[i]);
        coord_pass(u, a, sf);
        line_pass(u, a, sf);
    }
}

/* ---- leases (a network of edges) ---------------------------------------------------------------------- */

static void lease_name(const char *artcc, char out[STORE_SECTOR_MAX])
{
    nas_cat(out, STORE_SECTOR_MAX, "~auto/", artcc, (const char *)NULL);
}

static void claim_done(void *ctx, const v2srv_claim_result *res)
{
    au_claim *c = ctx;
    v2s_auto *u = c->au;
    au_lease *l;
    if (u == NULL || (l = au_lease_of(u, c->artcc)) == NULL || l->pending != c) {
        free(c);
        return;
    }
    l->pending = NULL;
    l->holder = res->rc == STORE_CONFLICT ? V2_SESSION_EDGE(res->row.owner_session) : 0;
    if (res->rc == 0 && res->row.owner_session == (long long)u->lease_session) {
        long long now = v2s_wall_ms(u->v);
        if (!l->held || res->row.term != l->term) {
            l->settle_ms = now + SETTLE_MS;
            log_info("v2 automation: running %s here (lease term %lld)", l->id, res->row.term);
            au_tower_forget(u, l->id); /* what an earlier term saw here is stale */
            v2s_auto_ask_plans(u->v);
        }
        l->held = 1;
        l->term = res->row.term;
        l->until_ms = c->sent_ms + LEASE_MS - MARGIN_MS;
    } else if (l->held) {
        log_info("v2 automation: %s runs elsewhere now", l->id);
        l->held = 0;
    }
    log_debug("v2 automation: lease on %s: rc %d, owner %lld term %lld", l->id, res->rc, res->row.owner_session,
              res->row.term);
    free(c);
}

static void lease_tick(v2s_auto *u)
{
    v2srv *v = u->v;
    long long now = v2s_wall_ms(v);
    size_t i;
    for (i = 0; i < u->nls; i++) {
        au_lease *l = &u->ls[i];
        if (v2s_fac_artcc(au_model(v), l->id) == NULL) {
            /* the operator took its data away */
            if (l->held && v->cfg.authority.release != NULL) {
                char name[STORE_SECTOR_MAX];
                lease_name(l->id, name);
                v->cfg.authority.release(v->cfg.authority.ud, name, (long long)u->lease_session);
                log_info("v2 automation: %s no longer run here (no data)", l->id);
            }
            l->held = 0;
            continue;
        }
        if (l->held && now >= l->until_ms) {
            log_warn("v2 automation: lease on %s not renewed in time: stopped here", l->id);
            l->held = 0;
        }
        if (l->pending != NULL || now < l->next_try_ms)
            continue;
        {
            store_sector want;
            au_claim *c = calloc(1, sizeof *c);
            if (c == NULL)
                continue;
            c->au = u;
            au_cpy(c->artcc, sizeof c->artcc, l->id);
            c->sent_ms = now;
            memset(&want, 0, sizeof want);
            lease_name(l->id, want.name);
            want.owner_cid = LEASE_CID;
            want.owner_session = (long long)u->lease_session;
            au_cpy(want.callsign, sizeof want.callsign, "AUTOMATION");
            want.claimed_at = v2s_unix_ms(v);
            want.lease_until = v2s_unix_ms(v) + LEASE_MS;
            l->pending = c;
            l->next_try_ms = now + RENEW_MS;
            v->cfg.authority.claim(v->cfg.authority.ud, &want, v2s_unix_ms(v), 0, claim_done, c);
        }
    }
}

/* ---- the pass ---------------------------------------------------------------------------------------------- */

static void pass(v2s_auto *u)
{
    v2srv *v = u->v;
    const v2s_fmodel *m = au_model(v);
    size_t i, k;
    if (m == NULL)
        return;
    u->now = v2s_now_ms(v);
    rplans_expire(u);
    au_gather_ctls(u);
    au_gather_pos(u);
    gather_plans(u);
    gather_targets(u);
    for (k = 0; k < u->ntg; k++) {
        au_seen *s = seen_of(u, u->tg[k].id, 1);
        if (s == NULL)
            continue;
        if (!u->tg[k].ground)
            s->air_ms = u->now ? u->now : 1u;
        u->tg[k].air_ms = s->air_ms;
    }
    for (i = 0; i < m->nartcc; i++) {
        const nas_artcc *a = &m->artcc[i];
        if (!au_runs_artcc(u, a->id))
            continue;
        run_artcc(u, a);
    }
    /* lift-offs */
    for (k = 0; k < u->ntg; k++) {
        au_tgt *t = &u->tg[k];
        au_seen *s = seen_of(u, t->id, 1);
        uint8_t air = (uint8_t)!t->ground;
        if (s == NULL)
            continue;
        if (s->airborne == 0 && air) {
            for (i = 0; i < m->nartcc; i++) {
                const nas_artcc *a = &m->artcc[i];
                if (!au_runs_artcc(u, a->id))
                    continue;
                owners_for(u, a);
                u->budget = PASS_WRITES;
                departed(u, a, t);
            }
        }
        s->airborne = air;
    }
    for (k = 0; k < u->nseen;) {
        if (au_tgt_by_id(u, u->seen[k].id) == NULL)
            u->seen[k] = u->seen[--u->nseen];
        else
            k++;
    }
}

void v2s_auto_poll(v2srv *v)
{
    v2s_auto *u = au_of(v);
    long long now;
    if (u == NULL || au_model(v) == NULL)
        return;
    now = v2s_wall_ms(v);
    if (now < u->next_ms)
        return;
    u->next_ms = now + (v->cfg.stars_pass_ms ? (long long)v->cfg.stars_pass_ms : PASS_MS);
    if (u->lease_mode)
        lease_tick(u);
    pass(u);
}

/* ---- leaving targets: coasts -------------------------------------------------------------------------------- */

static void leave_hook(void *ud, uint32_t slot, uint8_t reason)
{
    v2srv *v = ud;
    v2s_auto *u = au_of(v);
    const v2s_fmodel *md = au_model(v);
    const world_ent *x = world_get(v->wd, slot);
    const v2_motion *m;
    v2s_track_info k;
    size_t i;
    if (u == NULL || md == NULL || x == NULL || (x->info.kind != V2_ROLE_PILOT && x->info.kind != 0) ||
        !(reason == V2_UNBIND_LOGOFF || reason == V2_UNBIND_KILLED || reason == V2_UNBIND_TIMEOUT) ||
        (m = world_latest(v->wd, slot)) == NULL || !v2s_track_view(v, x->session, &k) || k.owner == 0)
        return;
    u->now = v2s_now_ms(v);
    au_gather_ctls(u);
    au_gather_pos(u);
    for (i = 0; i < md->nartcc; i++)
        if (au_runs_artcc(u, md->artcc[i].id))
            au_eram_left(u, &md->artcc[i], x->session, x->info.label, m, &k);
    for (i = 0; i < md->nartcc; i++) {
        const nas_artcc *a = &md->artcc[i];
        int ti, sf;
        nas_coastrec c;
        nas_trackrec tr;
        v2_pose p;
        double gs, trk;
        char tid[17];
        buf b;
        if (!au_runs_artcc(u, a->id) || (ti = au_tcp_of(a, au_pos_of(u, a, k.owner, x->session, k.owner_label))) < 0 ||
            (sf = a->tcp[ti].fac) < 0)
            continue;
        v2_model(m, u->now, &p);
        memset(&c, 0, sizeof c);
        au_cpy(c.aid, sizeof c.aid, x->info.label);
        c.lat = au_lat_deg(p.lat);
        c.lon = au_lon_deg(p.lon);
        c.has_alt = m->disc.xpdr_mode != V2_XPDR_STANDBY;
        c.alt_ft = (int32_t)lround((double)p.alt / 30.48);
        gs = sqrt((double)p.vn * (double)p.vn + (double)p.ve * (double)p.ve) / AU_CMS_PER_KT;
        trk = gs >= 1.0 ? atan2((double)p.ve, (double)p.vn) * (180.0 / AU_PI) : 0.0;
        c.gs_kt = (uint16_t)(gs < 5000.0 ? lround(gs) : 5000);
        c.trk_deg = trk < 0.0 ? trk + 360.0 : trk;
        c.start_ms = u->now ? u->now : 1u;
        c.owner = k.owner;
        au_cpy(c.owner_label, sizeof c.owner_label, k.owner_label);
        c.code = k.beacon;
        (void)au_trk_get(v, a->id, x->info.label, &tr);
        au_cpy(c.sp1, sizeof c.sp1, nas_sp1_visible(k.sp, &tr));
        au_cpy(c.sp2, sizeof c.sp2, k.sp2);
        c.temp_alt = k.temp_alt > 0 ? (int16_t)((k.temp_alt + 50u) / 100u) : (int16_t)-1;
        au_cpy(c.voice, sizeof c.voice, k.voice);
        c.list_ms = list_ms(v);
        c.keep_ms = keep_ms(v);
        nas_hex64(tid, x->session);
        buf_init(&b, 256);
        nas_put_coastrec(&b, &c);
        if (!b.err && v2s_facdata_server_put_s(v, a->fac[sf].id, NAS_FK_STARS_COAST, tid, c.owner,
                                               slice_make(b.p, b.len)) == 0)
            log_info("v2 automation: %s: %s coasts (its target left)", a->fac[sf].id, x->info.label);
        buf_free(&b);
        return;
    }
}

/* ---- life ------------------------------------------------------------------------------------------------ */

void v2s_auto_start(v2srv *v)
{
    v2s_auto *u = calloc(1, sizeof *u);
    if (u == NULL || v->fac == NULL) {
        free(u);
        return;
    }
    u->v = v;
    u->lease_mode = v->cfg.hooks.broadcast != NULL && v->cfg.authority.claim != NULL;
    u->lease_session = ((uint64_t)(v->cfg.edge_id & 0xffffu) << 48) | 0xffffffffffffull;
    v->fac->au = u;
    world_set_leave_hook(v->wd, leave_hook, v);
}

void v2s_auto_model(v2srv *v)
{
    v2s_auto *u = au_of(v);
    const v2s_fmodel *m = au_model(v);
    size_t i;
    if (u == NULL || m == NULL)
        return;
    for (i = 0; i < m->nartcc; i++) {
        au_lease *l;
        if (au_lease_of(u, m->artcc[i].id) != NULL)
            continue;
        if (au_grow((void **)&u->ls, &u->capls, u->nls, sizeof *u->ls) != 0)
            return;
        l = &u->ls[u->nls++];
        memset(l, 0, sizeof *l);
        au_cpy(l->id, sizeof l->id, m->artcc[i].id);
        l->held = !u->lease_mode; /* all-in-one: everything here */
    }
}

void v2s_auto_stop(v2srv *v)
{
    v2s_auto *u = au_of(v);
    size_t i;
    if (u == NULL)
        return;
    world_set_leave_hook(v->wd, NULL, NULL);
    for (i = 0; i < u->nls; i++) {
        if (u->ls[i].pending != NULL)
            u->ls[i].pending->au = NULL; /* its answer frees it */
        if (u->lease_mode && u->ls[i].held && v->cfg.authority.release != NULL) {
            char name[STORE_SECTOR_MAX];
            lease_name(u->ls[i].id, name);
            v->cfg.authority.release(v->cfg.authority.ud, name, (long long)u->lease_session);
        }
    }
    for (i = 0; i < u->nrp; i++)
        free(u->rp[i].msg);
    plan_free_all(u);
    free(u->rp);
    free(u->ls);
    free(u->ca);
    free(u->seen);
    free(u->tg);
    free(u->pl);
    free(u->ctl);
    free(u->pos);
    free(u->ch);
    free(u->sf);
    free(u->stf);
    free(u->sg);
    free(u);
    v->fac->au = NULL;
}

int v2s_auto_owns(v2srv *v, const char *facility, uint8_t kind)
{
    const v2s_fmodel *m = au_model(v);
    size_t i;
    int f;
    if (m == NULL)
        return 0;
    for (i = 0; i < m->nartcc; i++) {
        const nas_artcc *a = &m->artcc[i];
        const nas_fac *x;
        if ((f = nas_artcc_facility(a, facility)) < 0)
            continue;
        x = &a->fac[f];
        switch (kind) {
        case NAS_FK_STARS_LINE:
        case NAS_FK_STARS_COAST:
        case NAS_FK_STARS_CA:
        case NAS_FK_STARS_ATPA: return x->stars;
        case NAS_FK_CID:
        case NAS_FK_ERAM_CA:
        case NAS_FK_ERAM_LEVEL:
        case NAS_FK_TDLS:
        case NAS_FK_PLAN_CODE: return f == 0 || strcmp(facility, a->id) == 0;
        case NAS_FK_ASDEX_HOLD:
        case NAS_FK_ASDEX_ALERT:
        case NAS_FK_ASDEX_COAST: return x->has_asdex;
        case NAS_FK_SAID_COAST: return x->has_said;
        case NAS_FK_STRIP_PLAN: return x->has_strips;
        default: return 0;
        }
    }
    return 0;
}

/* ---- coverage (a network of edges) ------------------------------------------------------------------- */

static size_t area_add(v2srv_area *out, size_t n, size_t max, double lat, double lon, uint32_t range_nm)
{
    if (n >= max)
        return n;
    out[n].lat = lat;
    out[n].lon = lon;
    out[n].range_nm = range_nm;
    return n + 1u;
}

size_t v2srv_auto_areas(v2srv *v, v2srv_area *out, size_t max)
{
    v2s_auto *u = au_of(v);
    const v2s_fmodel *m = au_model(v);
    size_t i, k, n = 0;
    if (u == NULL || m == NULL)
        return 0;
    for (i = 0; i < m->nartcc; i++) {
        const nas_artcc *a = &m->artcc[i];
        const au_lease *l = au_lease_of(u, a->id);
        if (l == NULL || !l->held)
            continue;
        /* STARS areas */
        for (k = 0; k < a->narea; k++) {
            const nas_area *ar = &a->area[k];
            if (!ar->has_center || ar->fac < 0 || !a->fac[ar->fac].stars)
                continue;
            n = area_add(out, n, max, ar->center.lat, ar->center.lon, (uint32_t)(ar->range_nm > 0 ? ar->range_nm : 60));
        }
        /* ERAM coverage (conflict alert, coasts, computer ids of flights in it) */
        for (k = 0; k < a->nvis; k++)
            n = area_add(out, n, max, a->vis[k].lat, a->vis[k].lon, AU_ERAM_VIEW_NM);
        /* surface displays */
        for (k = 0; k < a->nfac; k++) {
            const nas_fac *f = &a->fac[k];
            if (f->has_asdex && f->has_tower)
                n = area_add(out, n, max, f->tower.lat, f->tower.lon,
                             (uint32_t)(f->asdex_range_nm > 0 ? f->asdex_range_nm : 10));
            if (f->has_said)
                n = area_add(out, n, max, f->said_tower.lat, f->said_tower.lon, (uint32_t)NAS_SAID_RANGE_NM);
        }
    }
    return n;
}

void v2s_fac_stats(v2srv *v, size_t *files, size_t *artccs, size_t *running)
{
    v2s_auto *u = au_of(v);
    const v2s_fmodel *m = au_model(v);
    size_t i;
    *files = v->fac != NULL ? v->fac->nf : 0;
    *artccs = m != NULL ? m->nartcc : 0;
    *running = 0;
    for (i = 0; u != NULL && m != NULL && i < m->nartcc; i++)
        *running += (size_t)au_runs_artcc(u, m->artcc[i].id);
}
