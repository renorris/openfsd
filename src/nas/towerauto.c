/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The surface automation: what an ATCT's leader engine works out for every
 * ASDE-X and SAID display of the facility, published as facility records.
 *
 * The leader (nas_tower_leader: the lowest live controlling session whose
 * position works the facility or whose client shows its surface displays,
 * the same at every engine) runs a pass each sweep over the targets in its
 * view:
 *   - coasted and dropped tracks: a track whose target goes away (logs off,
 *     leaves the coverage other than by climbing out of it) becomes an
 *     ASDEX_COAST (SAID_COAST) record with the lowest free three-digit id,
 *     dropped when its flight plan's destination is the facility's
 *     airport; the record goes after NAS_ASDEX_COAST_MS, or when the
 *     target is back (the same session tracked again, or a target of the
 *     same aircraft id whose code matches its plan);
 *   - suspended tracks: suspended for NAS_ASDEX_SUSPEND_MS ends the track
 *     (terminated: the target is unknown until tagged); two suspended
 *     tracks with one letter (two controllers at once) are told apart;
 *   - the arrival alert inhibits of the safety logic configuration that
 *     are NAS_ASDEX_INHIBIT_MS old;
 *   - safety logic alerts (ASDEX_ALERT per alert, cleared after
 *     NAS_SL_CLEAR_PASSES passes without it) and the active hold bars
 *     (ASDEX_HOLD), from the facility's surface geometry (surface.h).
 * A new leader takes the records over as they are. A pass writes at most
 * PASS_WRITES records: the rest waits for the next one.
 */
#include "nas/internal.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"

#define PASS_WRITES 12
#define MAX_ALERTS 64

static nas_ac *acx(const v2c_aircraft *a) { return a ? (nas_ac *)a->user : NULL; }
static const nas_artcc *art(const nas *e) { return e->artcc_i >= 0 ? &e->artcc[e->artcc_i] : NULL; }
static int is_pilot(const v2c_aircraft *a) { return a != NULL && a->kind == V2_ROLE_PILOT && acx(a) != NULL; }

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strlen(src) : 0;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

static int expired(uint32_t since, uint32_t now, uint32_t span) { return (int32_t)(now - since) >= (int32_t)span; }

/* ---- the leader --------------------------------------------------------------------------- */

static int works(const nas_pr_pos *p, const char *fac)
{
    return (p->primary || p->active) && (strcmp(p->facility, fac) == 0 || strcmp(p->radar_facility, fac) == 0);
}

uint64_t nas_tower_leader(nas *e, const char *fac)
{
    nas_leader_cand *c;
    size_t i;
    uint64_t r;
    uint32_t now = nas_net_ms(e);
    if (fac == NULL || fac[0] == '\0' || e->ps.n == 0 || (c = calloc(e->ps.n, sizeof *c)) == NULL)
        return 0;
    for (i = 0; i < e->ps.n; i++) {
        const nas_pr_ent *x = &e->ps.e[i];
        uint8_t k;
        c[i].session = x->session;
        for (k = 0; k < x->r.npos; k++)
            if (works(&x->r.pos[k], fac))
                c[i].works = 1;
        if (nas_posrec_shows(&x->r, fac))
            c[i].works = 1;
        c[i].controls = x->r.active && x->r.role != NAS_ROLE_OBSERVER;
        c[i].alive = !nas_posrec_stale(&x->r, now);
    }
    r = nas_leader_pick(c, e->ps.n);
    free(c);
    return r;
}

/* ---- records ------------------------------------------------------------------------------- */

typedef struct {
    nas *e;
    int budget;
} pass;

static int put_rec(pass *ps, const char *fac, uint8_t kind, const char *key, uint64_t subject, const buf *b)
{
    const nas_frec *r = nas_frec_get(ps->e, fac, kind, key);
    if (b->err)
        return -1;
    if (r != NULL && r->subject == subject && r->len == b->len && memcmp(r->val, b->p, b->len) == 0)
        return 0;
    if (ps->budget <= 0)
        return -1;
    ps->budget--;
    return nas_frec_put(ps->e, fac, kind, key, subject, b->p, b->len);
}

static int del_rec(pass *ps, const char *fac, uint8_t kind, const char *key)
{
    char f[NAS_FREC_FAC_MAX + 1], k[NAS_FREC_KEY_MAX + 1];
    if (ps->budget <= 0)
        return -1;
    ps->budget--;
    copy_str(f, sizeof f, fac);
    copy_str(k, sizeof k, key);
    nas_frec_del(ps->e, f, kind, k);
    return 0;
}

/* Record keys, copied (the store moves as records go). */
typedef struct {
    char (*k)[NAS_FREC_KEY_MAX + 1];
    size_t n, cap;
} keys;

static void keys_add(keys *s, const char *key)
{
    if (s->n == s->cap) {
        size_t nc = s->cap ? s->cap * 2u : 16u;
        char (*q)[NAS_FREC_KEY_MAX + 1] = realloc(s->k, nc * sizeof *q);
        if (q == NULL)
            return;
        s->k = q;
        s->cap = nc;
    }
    copy_str(s->k[s->n++], NAS_FREC_KEY_MAX + 1, key);
}

static void keys_of(nas *e, const char *fac, uint8_t kind, keys *s)
{
    size_t i;
    memset(s, 0, sizeof *s);
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        if (r->kind == kind && strcmp(r->fac, fac) == 0)
            keys_add(s, r->key);
    }
}

static uint8_t coast_kind(int sys) { return sys == 1 ? NAS_FK_SAID_COAST : NAS_FK_ASDEX_COAST; }
static uint8_t annot_kind(int sys) { return sys == 1 ? NAS_FK_SAID_ANNOT : NAS_FK_ASDEX_ANNOT; }

/* ---- what the leader remembers -------------------------------------------------------------- */

static nas_tower_tracked *trk_find(nas *e, const char *fac, int sys, uint64_t session)
{
    size_t i;
    for (i = 0; i < e->tower.ntrk; i++) {
        nas_tower_tracked *t = &e->tower.trk[i];
        if (t->session == session && t->sys == sys && strcmp(t->fac, fac) == 0)
            return t;
    }
    return NULL;
}

static nas_tower_tracked *trk_add(nas *e, const char *fac, int sys, uint64_t session)
{
    nas_tower_tracked *t;
    if (e->tower.ntrk == e->tower.captrk) {
        size_t nc = e->tower.captrk ? e->tower.captrk * 2u : 32u;
        nas_tower_tracked *q = realloc(e->tower.trk, nc * sizeof *q);
        if (q == NULL)
            return NULL;
        e->tower.trk = q;
        e->tower.captrk = nc;
    }
    t = &e->tower.trk[e->tower.ntrk++];
    memset(t, 0, sizeof *t);
    copy_str(t->fac, sizeof t->fac, fac);
    t->sys = sys;
    t->session = session;
    return t;
}

static void trk_forget(nas *e, size_t i) { e->tower.trk[i] = e->tower.trk[--e->tower.ntrk]; }

static nas_tower_alert_count *ac_find(nas *e, const char *fac, const char *key, int add)
{
    size_t i;
    nas_tower_alert_count *c;
    for (i = 0; i < e->tower.nac; i++)
        if (strcmp(e->tower.ac[i].key, key) == 0 && strcmp(e->tower.ac[i].fac, fac) == 0)
            return &e->tower.ac[i];
    if (!add)
        return NULL;
    if (e->tower.nac == e->tower.capac) {
        size_t nc = e->tower.capac ? e->tower.capac * 2u : 16u;
        nas_tower_alert_count *q = realloc(e->tower.ac, nc * sizeof *q);
        if (q == NULL)
            return NULL;
        e->tower.ac = q;
        e->tower.capac = nc;
    }
    c = &e->tower.ac[e->tower.nac++];
    memset(c, 0, sizeof *c);
    copy_str(c->fac, sizeof c->fac, fac);
    copy_str(c->key, sizeof c->key, key);
    return c;
}

void nas_tower_auto_free(nas *e)
{
    free(e->tower.trk);
    free(e->tower.ac);
    e->tower.trk = NULL;
    e->tower.ac = NULL;
    e->tower.ntrk = e->tower.captrk = e->tower.nac = e->tower.capac = 0;
}

/* ---- coasted and dropped tracks --------------------------------------------------------------- */

typedef struct {
    nas *e;
    const char *fac;
    int sys, slot;
} fctx;

typedef struct {
    fctx *f;
    pass *ps;
} track_walk;

static void track_one(void *ctx, v2c_aircraft *a)
{
    track_walk *w = ctx;
    nas *e = w->f->e;
    nas_sl_coast snap;
    nas_tower_tracked *t;
    int silent = 0;
    if (!is_pilot(a))
        return;
    t = trk_find(e, w->f->fac, w->f->sys, a->session);
    if (nas_tower_snap(e, a, w->f->sys, w->f->slot, &snap, &silent)) {
        if (t == NULL && (t = trk_add(e, w->f->fac, w->f->sys, a->session)) == NULL)
            return;
        copy_str(t->id, sizeof t->id, acx(a)->id);
        t->snap = snap;
        t->seen = 1;
        t->departed = 0;
    } else if (t != NULL) {
        t->seen = 0;
        t->departed = (uint8_t)silent;
        if (silent)
            t->id[0] = '\0'; /* nothing to coast: forgotten below */
    }
}

static int coast_used(void *ud, const char *id)
{
    fctx *f = ud;
    size_t i;
    for (i = 0; i < nas_frec_count(f->e); i++) {
        const nas_frec *r = nas_frec_at(f->e, i);
        nas_sl_coast c;
        if (r->kind == coast_kind(f->sys) && strcmp(r->fac, f->fac) == 0 &&
            nas_read_sl_coast(slice_make((const char *)r->val, r->len), &c) == 0 && strcmp(c.coast_id, id) == 0)
            return 1;
    }
    return 0;
}

/* Targets lost since the last pass get their coast records. */
static void coast_new(fctx *f, pass *ps)
{
    nas *e = f->e;
    track_walk w;
    size_t i;
    for (i = 0; i < e->tower.ntrk; i++)
        if (e->tower.trk[i].sys == f->sys && strcmp(e->tower.trk[i].fac, f->fac) == 0)
            e->tower.trk[i].seen = 0;
    w.f = f;
    w.ps = ps;
    v2c_each(e->c, track_one, &w);
    for (i = 0; i < e->tower.ntrk;) {
        nas_tower_tracked *t = &e->tower.trk[i];
        nas_sl_coast c;
        buf b;
        if (t->sys != f->sys || strcmp(t->fac, f->fac) != 0 || t->seen) {
            i++;
            continue;
        }
        if (t->departed || t->id[0] == '\0' || nas_frec_get(e, f->fac, coast_kind(f->sys), t->id) != NULL) {
            trk_forget(e, i);
            continue;
        }
        c = t->snap;
        nas_sl_coast_id(coast_used, f, c.coast_id);
        c.until_ms = nas_net_ms(e) + nas_tower_coast_ms(e);
        buf_init(&b, 512);
        nas_put_sl_coast(&b, &c);
        if (c.coast_id[0] == '\0' || put_rec(ps, f->fac, coast_kind(f->sys), t->id, 0, &b) == 0)
            trk_forget(e, i); /* written (or no id left: it is not listed) */
        else
            i++; /* no writes left this pass */
        buf_free(&b);
    }
}

typedef struct {
    fctx *f;
    const nas_sl_coast *c;
    int back;
} back_walk;

static void back_one(void *ctx, v2c_aircraft *a)
{
    back_walk *w = ctx;
    nas_sl_coast snap;
    int silent;
    if (w->back || !is_pilot(a))
        return;
    if (a->session != w->c->target && strcmp(acx(a)->name, w->c->aircraft_id) != 0)
        return;
    if (!nas_tower_snap(w->f->e, a, w->f->sys, w->f->slot, &snap, &silent))
        return;
    /* the same target, or one with its aircraft id squawking its plan's code */
    if (a->session == w->c->target || snap.callsign[0] != '\0')
        w->back = 1;
}

/* Coast records that are over: timed out, or their target is back. */
static void coast_end(fctx *f, pass *ps)
{
    nas *e = f->e;
    keys ks;
    size_t i;
    uint32_t now = nas_net_ms(e);
    keys_of(e, f->fac, coast_kind(f->sys), &ks);
    for (i = 0; i < ks.n; i++) {
        const nas_frec *r = nas_frec_get(e, f->fac, coast_kind(f->sys), ks.k[i]);
        nas_sl_coast c;
        back_walk w;
        if (r == NULL)
            continue;
        if (nas_read_sl_coast(slice_make((const char *)r->val, r->len), &c) != 0 || expired(c.until_ms, now, 0)) {
            (void)del_rec(ps, f->fac, coast_kind(f->sys), ks.k[i]);
            continue;
        }
        w.f = f;
        w.c = &c;
        w.back = 0;
        v2c_each(e->c, back_one, &w);
        if (w.back)
            (void)del_rec(ps, f->fac, coast_kind(f->sys), ks.k[i]);
    }
    free(ks.k);
}

/* Suspended tracks: an hour ends them; letters stay unique
 * (nas_sl_suspend_pass). */
static void suspend_pass(fctx *f, pass *ps)
{
    nas *e = f->e;
    keys ks;
    nas_sl_susp *t;
    size_t *at, i, n = 0;
    keys_of(e, f->fac, annot_kind(f->sys), &ks);
    t = ks.n ? calloc(ks.n, sizeof *t) : NULL;
    at = ks.n ? calloc(ks.n, sizeof *at) : NULL;
    for (i = 0; t != NULL && at != NULL && i < ks.n; i++) {
        const nas_frec *r = nas_frec_get(e, f->fac, annot_kind(f->sys), ks.k[i]);
        nas_tower_annot an;
        if (r == NULL || nas_read_tower_annot(slice_make((const char *)r->val, r->len), &an) != 0 || !an.suspended)
            continue;
        memcpy(t[n].letter, an.coast_id, sizeof t[n].letter);
        t[n].letter[3] = '\0';
        t[n].since_ms = an.suspended_ms;
        at[n++] = i;
    }
    if (n > 0 && nas_sl_suspend_pass(t, n, nas_net_ms(e), nas_tower_suspend_ms(e)) > 0) {
        for (i = 0; i < n; i++) {
            const nas_frec *r = nas_frec_get(e, f->fac, annot_kind(f->sys), ks.k[at[i]]);
            nas_tower_annot an;
            buf b;
            if ((!t[i].expired && !t[i].changed) || r == NULL ||
                nas_read_tower_annot(slice_make((const char *)r->val, r->len), &an) != 0)
                continue;
            if (t[i].expired) { /* the track ends: the target is unknown until tagged */
                an.suspended = 0;
                an.suspended_ms = 0;
                an.coast_id[0] = '\0';
                an.terminated = 1;
                an.tagged = 0;
            } else if (t[i].letter[0] != '\0') {
                memcpy(an.coast_id, t[i].letter, 2);
            } else {
                continue;
            }
            buf_init(&b, 256);
            nas_put_tower_annot(&b, &an);
            (void)put_rec(ps, f->fac, annot_kind(f->sys), ks.k[at[i]], r->subject, &b);
            buf_free(&b);
        }
    }
    free(t);
    free(at);
    free(ks.k);
}

/* ---- safety logic ------------------------------------------------------------------------------ */

typedef struct {
    fctx *f;
    nas_sl_target *t;
    nas_sl_class *cls;
    char (*label)[16];
    size_t n, cap;
} sl_walk;

static void sl_one(void *ctx, v2c_aircraft *a)
{
    sl_walk *w = ctx;
    if (!is_pilot(a))
        return;
    if (w->n == w->cap) {
        size_t nc = w->cap ? w->cap * 2u : 32u;
        nas_sl_target *t = realloc(w->t, nc * sizeof *t);
        char (*l)[16];
        if (t == NULL)
            return;
        w->t = t;
        l = realloc(w->label, nc * sizeof *l);
        if (l == NULL)
            return;
        w->label = l;
        w->cap = nc;
    }
    if (nas_tower_sl_target(w->f->e, a, w->f->slot, &w->t[w->n], w->label[w->n]) == 0)
        w->n++;
}

static void safety_pass(fctx *f, pass *ps)
{
    nas *e = f->e;
    const nas_sl_airport *ap = nas_tower_geometry(e, f->fac);
    nas_sl_state st;
    nas_sl_rules rules;
    sl_walk w;
    nas_sl_alert *al;
    size_t n = 0, i;
    uint32_t now = nas_net_ms(e);
    keys ks;
    nas_tower_state_of(e, f->fac, &st);
    if (st.ninhib > 0 && nas_sl_expire(&st, now, nas_tower_inhibit_ms(e)) > 0) {
        buf b;
        buf_init(&b, 1024);
        nas_put_sl_state(&b, &st);
        (void)put_rec(ps, f->fac, NAS_FK_ASDEX_SAFETY, "", 0, &b);
        buf_free(&b);
    }
    if (ap == NULL)
        return;
    nas_tower_rules(e, f->fac, &st, &rules);
    memset(&w, 0, sizeof w);
    w.f = f;
    v2c_each(e->c, sl_one, &w);
    for (i = 0; i < w.n; i++)
        w.t[i].label = w.label[i]; /* the array moved as it grew */
    w.cls = w.n ? calloc(w.n, sizeof *w.cls) : NULL;
    al = calloc(MAX_ALERTS, sizeof *al);
    if ((w.n && w.cls == NULL) || al == NULL)
        goto out;
    for (i = 0; i < w.n; i++)
        nas_sl_classify(ap, &w.t[i], &w.cls[i]);
    n = nas_sl_alerts(ap, &rules, &st, now, nas_tower_inhibit_ms(e), w.t, w.cls, w.n, al, MAX_ALERTS);
    for (i = 0; i < n; i++) {
        const nas_frec *r = nas_frec_get(e, f->fac, NAS_FK_ASDEX_ALERT, al[i].id);
        nas_sl_alert old;
        uint32_t since = now;
        nas_tower_alert_count *c = ac_find(e, f->fac, al[i].id, 0);
        buf b;
        if (r != NULL && nas_read_sl_alert_rec(slice_make((const char *)r->val, r->len), &old, &since) != 0)
            since = now;
        if (c != NULL)
            c->clear = 0;
        if (strlen(al[i].id) > NAS_FREC_KEY_MAX)
            continue;
        buf_init(&b, 512);
        nas_put_sl_alert_rec(&b, &al[i], since);
        (void)put_rec(ps, f->fac, NAS_FK_ASDEX_ALERT, al[i].id, 0, &b);
        buf_free(&b);
    }
    /* alerts no longer found go after NAS_SL_CLEAR_PASSES passes */
    keys_of(e, f->fac, NAS_FK_ASDEX_ALERT, &ks);
    for (i = 0; i < ks.n; i++) {
        size_t k;
        nas_tower_alert_count *c;
        for (k = 0; k < n && strcmp(al[k].id, ks.k[i]) != 0; k++)
            ;
        if (k < n)
            continue;
        if ((c = ac_find(e, f->fac, ks.k[i], 1)) == NULL)
            continue;
        if (++c->clear >= NAS_SL_CLEAR_PASSES && del_rec(ps, f->fac, NAS_FK_ASDEX_ALERT, ks.k[i]) == 0)
            *c = e->tower.ac[--e->tower.nac];
    }
    free(ks.k);
    if (ap->nbar > 0) {
        uint8_t in_use[NAS_SL_MAX_RWY], *on = calloc(ap->nbar, 1);
        if (on != NULL) {
            buf b;
            nas_sl_in_use(ap, w.cls, w.n, in_use);
            for (i = 0; i < ap->nbar; i++)
                on[i] = (uint8_t)nas_sl_bar_active(ap, &rules, in_use, i);
            buf_init(&b, 1024);
            nas_put_sl_holds_rec(&b, ap, on);
            (void)put_rec(ps, f->fac, NAS_FK_ASDEX_HOLD, "", 0, &b);
            buf_free(&b);
            free(on);
        }
    }
out:
    free(al);
    free(w.cls);
    free(w.t);
    free(w.label);
}

/* ---- the pass ------------------------------------------------------------------------------------ */

static void facility_pass(nas *e, const char *fac, pass *ps)
{
    const nas_artcc *a = art(e);
    int fi = nas_artcc_facility(a, fac), sys;
    fctx f;
    if (fi < 0)
        return;
    memset(&f, 0, sizeof f);
    f.e = e;
    f.fac = fac;
    if ((f.slot = nas_tower_slot_of(e, fac, 1)) < 0)
        return;
    for (sys = 0; sys < 2; sys++) {
        if (sys == 0 ? !(a->fac[fi].has_asdex && a->fac[fi].has_tower) : !a->fac[fi].has_said)
            continue;
        f.sys = sys;
        coast_new(&f, ps);
        coast_end(&f, ps);
        suspend_pass(&f, ps);
        if (sys == 0)
            safety_pass(&f, ps);
    }
}

/* The facilities this engine could lead: those its positions work and
 * those its client shows. */
static size_t candidates(nas *e, char out[][NAS_ID_MAX + 1], size_t max)
{
    const nas_artcc *a = art(e);
    size_t n = nas_tower_shows(e, out, max), i, j;
    const nas_pos *p[NAS_SEC_MAX + 1];
    size_t np = 0;
    if (e->pos != NULL)
        p[np++] = e->pos;
    for (i = 0; i < NAS_SEC_MAX; i++)
        if (e->sec[i].pos != NULL && e->sec[i].active)
            p[np++] = e->sec[i].pos;
    for (i = 0; i < np; i++) {
        const char *id;
        if (p[i]->fac < 0 || (size_t)p[i]->fac >= a->nfac)
            continue;
        id = a->fac[p[i]->fac].id;
        for (j = 0; j < n && strcmp(out[j], id) != 0; j++)
            ;
        if (j == n && n < max)
            copy_str(out[n++], NAS_ID_MAX + 1, id);
    }
    return n;
}

void nas_tower_auto(nas *e)
{
    const nas_artcc *a = art(e);
    char fac[NAS_PR_MAX_SHOWS + NAS_SEC_MAX + 1][NAS_ID_MAX + 1];
    size_t n, i;
    pass ps;
    if (a == NULL || e->c == NULL || e->self == 0 || e->ps.no_write)
        return;
    n = candidates(e, fac, sizeof fac / sizeof fac[0]);
    ps.e = e;
    ps.budget = PASS_WRITES;
    for (i = 0; i < n; i++) {
        int fi = nas_artcc_facility(a, fac[i]);
        if (fi < 0 || !(a->fac[fi].has_asdex || a->fac[fi].has_said))
            continue;
        if (nas_tower_leader(e, fac[i]) != e->self) {
            /* not ours (any more): what we remembered is the new leader's to know */
            size_t k;
            for (k = 0; k < e->tower.ntrk;)
                if (strcmp(e->tower.trk[k].fac, fac[i]) == 0)
                    trk_forget(e, k);
                else
                    k++;
            continue;
        }
        facility_pass(e, fac[i], &ps);
    }
}
