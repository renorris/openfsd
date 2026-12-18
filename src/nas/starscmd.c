/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* STARS commands (ProcessStarsCommand): the grammar (starsgram.c) says what
 * a command line and its clicks mean; this file does it.
 *
 * Everything another controller sees goes where they read it: the v2 track
 * (owner, handoffs, point-outs, codes, scratchpads, temporary altitude,
 * voice type), the flight plan (requested altitude, type, rules), and the
 * facility records (NAS_TRACK for the data block state, STARS_TCP for one
 * TCP's display state, STARS_CONSOL, STARS_UNSUP and STARS_COORD). The
 * client's own preview and readout areas are the only local state.
 */
#include "nas/starsint.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "atc/starsgeo.h"
#include "nas/tower.h"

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

static void copy_slice(char *dst, size_t cap, slice v)
{
    size_t n = v.n < cap - 1u ? v.n : cap - 1u;
    if (n)
        memcpy(dst, v.p, n);
    dst[n] = '\0';
}

typedef struct {
    nas *e;
    nas_conn *c;
    const nas_stars_cmd *cmd;
    nas_sx x;
    nas_secondary *sec;
    const nas_pos *pos;   /* the display's position */
    const nas_artcc *a;
    int sf;               /* its STARS facility */
    int ti;               /* its TCP (-1 none) */
    uint64_t me;
    v2c_aircraft *t;      /* the target: an aircraft, ... */
    nas_ac *tx;
    int have_ub;          /* ... or an unsupported data block */
    ns_unsup ub;
    char ub_fac[NAS_FREC_FAC_MAX + 1], ub_id[NAS_FREC_KEY_MAX + 1];
    int have_coast;       /* ... or a coasting track */
    nas_coastrec co;
    char co_fac[NAS_FREC_FAC_MAX + 1], co_id[17];
    const char *log;
} K;

#define OK NULL

static const char *fail(K *k, const char *err, const char *why)
{
    k->log = why;
    return err;
}

static const char *sent(K *k, int rc) { return rc == 0 ? OK : fail(k, NAS_E_ILL_FNCT, "Not connected."); }

static int mine(const K *k, uint64_t s) { return s != 0 && nas_mine(k->e, s, k->t ? k->t->session : 0); }

static int ours(const K *k) { return k->t != NULL && k->tx->have_track && mine(k, k->tx->trk.owner); }

/* A track a controller on our position owns: ours first. */
static int take_from_coworker(K *k)
{
    if (!k->tx->have_track || k->tx->trk.owner == k->me || !mine(k, k->tx->trk.owner))
        return 0;
    if (nas_send_atc_data(k->e, V2_ATC_INIT_TRACK, k->t->session, NULL) != 0)
        return -1;
    nas_sec_took(k->e, k->sec, k->t->session);
    return 0;
}

static void tcp_text(const K *k, int ti, char out[24]) { nas_tcp_text(&k->a->tcp[ti], out); }

/* A TCP of our facility as typed (subset: ours when left out). */
static int tcp_named(const K *k, const char *typed)
{
    int sub;
    char sec[8];
    size_t i;
    if (!nas_sx_tcp(typed, &sub, sec, sizeof sec))
        return -1;
    if (sub < 0)
        sub = k->ti >= 0 ? k->a->tcp[k->ti].subset : 1;
    for (i = 0; i < k->a->ntcp; i++)
        if (k->a->tcp[i].fac == k->sf && k->a->tcp[i].subset == sub && strcmp(k->a->tcp[i].sector, sec) == 0)
            return (int)i;
    return -1;
}

static uint64_t tcp_worker(K *k, int ti)
{
    ns_consol c;
    uint64_t s = 0;
    if (ns_consol_build(k->e, k->sf, &c) == 0)
        s = ns_consol_session(&c, ti);
    ns_consol_free(&c);
    return s;
}

/* The receiver a handoff or point-out id names: its session, or 0. */
static uint64_t receiver(K *k, int pointout)
{
    const nas_sx *x = &k->x;
    if (strchr(x->id, '_') != NULL) {
        uint64_t s = nas_atc_named(k->e, x->id);
        const nas_pos *p = s ? nas_pos_of(k->e, s, x->id, NULL) : NULL;
        /* point-outs stay in the STARS system */
        if (pointout && (p == NULL || nas_artcc_stars_facility(k->a, p->fac) != k->sf))
            return 0;
        return s;
    }
    if (x->ho_kind == NAS_HO_TCP) {
        int ti = tcp_named(k, x->id);
        if (ti >= 0)
            return tcp_worker(k, ti);
    }
    return nas_stars_handoff_target(k->e, k->a->fac[k->sf].id, k->ti >= 0 ? k->a->tcp[k->ti].subset : 1, x->id,
                                    pointout);
}

/* ---- the shared data block state (NAS_TRACK) ---------------------------------------------- */

typedef struct {
    nas_trackrec r;
} trk;

static void trk_get(K *k, trk *t) { (void)nas_trk_get(k->e, k->t->label, &t->r); }

static const char *trk_put(K *k, trk *t)
{
    return nas_trk_put(k->e, k->t->label, k->t->session, &t->r) == 0 ? OK : fail(k, NAS_E_ILL_FNCT, "Not connected.");
}

/* ---- unsupported data blocks ---------------------------------------------------------------- */

static const char *ub_put(K *k)
{
    return ns_unsup_put(k->e, k->ub_fac, k->ub_id, &k->ub.u) == 0 ? OK : fail(k, NAS_E_ILL_FNCT, "Not connected.");
}

static int ub_ours(const K *k) { return k->have_ub && k->ub.u.owner != 0 && nas_mine(k->e, k->ub.u.owner, 0); }

static void ub_take(K *k, const ns_unsup *b)
{
    k->have_ub = 1;
    k->ub = *b;
    copy_str(k->ub_fac, sizeof k->ub_fac, b->r->fac);
    copy_str(k->ub_id, sizeof k->ub_id, b->r->key);
}

/* The block's flight joins an aircraft's track: the track takes the
 * block's data, and the block goes. */
static const char *ub_join(K *k, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    if (strcmp(x->name, k->ub.u.aid) != 0)
        return fail(k, NAS_E_ILL_TRK, "The block is another flight's.");
    if (x->have_track && x->trk.owner != 0 && !nas_mine(k->e, x->trk.owner, a->session))
        return fail(k, NAS_E_ILL_TRK, "Another position owns the track.");
    if (nas_send_atc_data(k->e, V2_ATC_INIT_TRACK, a->session, NULL) != 0)
        return fail(k, NAS_E_ILL_FNCT, "Not connected.");
    nas_sec_took(k->e, k->sec, a->session);
    if (k->ub.u.sp1[0])
        (void)nas_sp1_write(k->e, a, k->ub.u.sp1);
    if (k->ub.u.sp2[0])
        (void)nas_send_atc_data(k->e, V2_ATC_SCRATCHPAD2, a->session, k->ub.u.sp2);
    if (k->ub.u.temp_alt > 0) {
        char ft[12];
        (void)nas_dec(ft, sizeof ft, (long long)k->ub.u.temp_alt * 100, 0);
        (void)nas_send_atc_data(k->e, V2_ATC_TEMP_ALT, a->session, ft);
    }
    (void)ns_unsup_delete(k->e, &k->ub);
    return OK;
}

/* ---- coasting tracks ---------------------------------------------------------------------------- */

static int co_ours(const K *k) { return k->have_coast && k->co.owner != 0 && nas_mine(k->e, k->co.owner, 0); }

static void co_drop(K *k)
{
    nas_frec_del(k->e, k->co_fac, NAS_FK_STARS_COAST, k->co_id);
    k->have_coast = 0;
}

/* The coasting track's block joins its target's track (the aircraft ids
 * match): the track takes its data, and the coasting track goes. */
static const char *co_join(K *k, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    if (strcmp(x->name, k->co.aid) != 0)
        return fail(k, NAS_E_ILL_TRK, "The coasting track is another flight's.");
    if (x->have_track && x->trk.owner != 0 && !nas_mine(k->e, x->trk.owner, a->session))
        return fail(k, NAS_E_ILL_TRK, "Another position owns the track.");
    if (nas_send_atc_data(k->e, V2_ATC_INIT_TRACK, a->session, NULL) != 0)
        return fail(k, NAS_E_ILL_FNCT, "Not connected.");
    nas_sec_took(k->e, k->sec, a->session);
    if (k->co.code <= 07777u && (!x->have_track || x->trk.beacon != k->co.code)) {
        char code[8];
        unsigned c = k->co.code;
        (void)nas_dec(code, sizeof code, (long long)(((c >> 9) & 7u) * 1000u + ((c >> 6) & 7u) * 100u +
                                                    ((c >> 3) & 7u) * 10u + (c & 7u)),
                      4);
        (void)nas_send_atc_data(k->e, V2_ATC_BEACON, a->session, code);
    }
    if (k->co.sp1[0])
        (void)nas_sp1_write(k->e, a, k->co.sp1);
    if (k->co.sp2[0])
        (void)nas_send_atc_data(k->e, V2_ATC_SCRATCHPAD2, a->session, k->co.sp2);
    if (k->co.temp_alt > 0) {
        char ft[12];
        (void)nas_dec(ft, sizeof ft, (long long)k->co.temp_alt * 100, 0);
        (void)nas_send_atc_data(k->e, V2_ATC_TEMP_ALT, a->session, ft);
    }
    co_drop(k);
    return OK;
}

/* ---- tracks ---------------------------------------------------------------------------------- */

/* INIT CNTL: only an associated track (a flight plan, an assigned code,
 * and the target squawks it). */
static const char *initiate_checked(K *k)
{
    if (!k->have_ub && !k->have_coast && !ours(k)) {
        const nas_ac *x = k->tx;
        int squawk = k->t->m.disc.xpdr_mode != V2_XPDR_STANDBY;
        if (x->fp == NULL && nas_plan_by_label(k->e, k->t->label) == NULL)
            return fail(k, NAS_E_NO_FLIGHT, "The track has no flight plan.");
        if (!nas_auto_associated(squawk, k->t->m.disc.xpdr_code, x->have_track ? x->trk.beacon : V2_CODE_NONE,
                                 x->name, x->name))
            return fail(k, NAS_E_ILL_TRK, "The track is not associated: it does not squawk its assigned code.");
    }
    return OK;
}

static const char *initiate(K *k)
{
    if (k->have_coast)
        return co_ours(k) ? OK : fail(k, NAS_E_ILL_TRK, "Another position owns the track.");
    if (k->have_ub)
        return ub_ours(k) ? OK : fail(k, NAS_E_ILL_TRK, "Another position owns the block.");
    if (ours(k))
        return OK;
    if (k->tx->have_track && k->tx->trk.owner != 0)
        return fail(k, NAS_E_ILL_TRK, "Another position owns the track.");
    if (nas_send_atc_data(k->e, V2_ATC_INIT_TRACK, k->t->session, NULL) != 0)
        return fail(k, NAS_E_ILL_FNCT, "Not connected.");
    nas_sec_took(k->e, k->sec, k->t->session);
    return OK;
}

static const char *terminate(K *k)
{
    trk t;
    if (k->have_coast) {
        if (!co_ours(k))
            return fail(k, NAS_E_ILL_TRK, "The track is not ours.");
        co_drop(k);
        return OK;
    }
    if (k->have_ub) {
        if (!ub_ours(k))
            return fail(k, NAS_E_ILL_TRK, "The block is not ours.");
        (void)ns_unsup_delete(k->e, &k->ub);
        return OK;
    }
    if (!ours(k))
        return fail(k, NAS_E_ILL_TRK, "The track is not ours.");
    if (take_from_coworker(k) != 0 || nas_send_atc_data(k->e, V2_ATC_DROP_TRACK, k->t->session, NULL) != 0)
        return fail(k, NAS_E_ILL_FNCT, "Not connected.");
    /* what belonged to the track control goes with it */
    trk_get(k, &t);
    t.r.nfql = 0;
    t.r.rd_by = t.r.rd_to = 0;
    return trk_put(k, &t);
}

typedef struct {
    K *k;
    size_t n;
    uint64_t *s;
} owned_ctx;

static void owned_one(void *ctx, v2c_aircraft *a)
{
    owned_ctx *o = ctx;
    if (is_pilot(a) && acx(a)->have_track && acx(a)->trk.owner != 0 && nas_mine(o->k->e, acx(a)->trk.owner, a->session)) {
        uint64_t *p = realloc(o->s, (o->n + 1u) * sizeof *p);
        if (p == NULL)
            return;
        o->s = p;
        o->s[o->n++] = a->session;
    }
}

/* <F4>ALL: drop every track and block of ours. */
static const char *terminate_all(K *k)
{
    owned_ctx o;
    size_t i;
    o.k = k;
    o.n = 0;
    o.s = NULL;
    if (k->e->c != NULL)
        v2c_each(k->e->c, owned_one, &o);
    for (i = 0; i < o.n; i++) {
        k->t = v2c_find_session(k->e->c, o.s[i]);
        if (is_pilot(k->t)) {
            k->tx = acx(k->t);
            (void)terminate(k);
        }
    }
    free(o.s);
    k->t = NULL;
    for (;;) {
        size_t j;
        int done = 1;
        for (j = 0; j < nas_frec_count(k->e); j++) {
            ns_unsup b;
            const nas_frec *r = nas_frec_at(k->e, j);
            if (ns_unsup_get(k->e, r->key, &b) && b.u.owner != 0 && nas_mine(k->e, b.u.owner, 0)) {
                (void)ns_unsup_delete(k->e, &b);
                done = 0;
                break;
            }
            if (r->kind == NAS_FK_STARS_COAST && ns_coast_get(k->e, r->key, &k->co, k->co_fac)) {
                copy_str(k->co_id, sizeof k->co_id, r->key);
                k->have_coast = 1;
                if (co_ours(k)) {
                    co_drop(k);
                    done = 0;
                    break;
                }
                k->have_coast = 0;
            }
        }
        if (done)
            break;
    }
    return OK;
}

/* Accept a handoff offered to us, or take back one we offered. */
static const char *handoff_answer(K *k)
{
    const nas_track *t;
    if (k->have_ub) {
        if (k->ub.u.handoff_to != 0 && nas_mine(k->e, k->ub.u.handoff_to, 0)) {
            k->ub.u.owner = k->me;
            copy_str(k->ub.u.owner_label, sizeof k->ub.u.owner_label, k->e->callsign);
            k->ub.u.handoff_to = 0;
            return ub_put(k);
        }
        if (ub_ours(k) && k->ub.u.handoff_to != 0) {
            k->ub.u.handoff_to = 0;
            return ub_put(k);
        }
        return fail(k, NAS_E_ILL_TRK, "No handoff on this block.");
    }
    t = &k->tx->trk;
    if (k->tx->have_track && mine(k, t->handoff_to) && t->owner != 0) {
        if (nas_send_handoff(k->e, V2_HANDOFF_ACCEPT, t->owner, k->t->session) != 0)
            return fail(k, NAS_E_ILL_FNCT, "Not connected.");
        nas_sec_took(k->e, k->sec, k->t->session);
        return OK;
    }
    if (ours(k) && t->handoff_to != 0)
        return sent(k, nas_send_handoff(k->e, V2_HANDOFF_CANCEL, t->handoff_to, k->t->session));
    return fail(k, NAS_E_ILL_TRK, "No handoff on this track.");
}

static const char *handoff(K *k, uint64_t to)
{
    const nas_track *t;
    if (to == 0)
        return fail(k, NAS_E_ILL_POS, "Nobody works that position.");
    if (nas_mine(k->e, to, 0))
        return fail(k, NAS_E_ILL_POS, "That position is this one.");
    if (k->have_ub) {
        if (!ub_ours(k))
            return fail(k, NAS_E_ILL_TRK, "The block is not ours.");
        k->ub.u.handoff_to = to;
        return ub_put(k);
    }
    t = &k->tx->trk;
    if (k->tx->have_track && mine(k, t->handoff_to) && t->owner != 0 && !mine(k, t->owner)) {
        /* redirect a handoff offered to us */
        trk r;
        if (nas_send_handoff(k->e, V2_HANDOFF_REQUEST, to, k->t->session) != 0)
            return fail(k, NAS_E_ILL_FNCT, "Not connected.");
        trk_get(k, &r);
        r.r.rd_by = k->me;
        r.r.rd_to = to;
        return trk_put(k, &r);
    }
    if (!ours(k))
        return fail(k, NAS_E_ILL_TRK, "The track is not ours.");
    if (t->handoff_to == to)
        return OK;
    if (take_from_coworker(k) != 0 || nas_send_handoff(k->e, V2_HANDOFF_REQUEST, to, k->t->session) != 0)
        return fail(k, NAS_E_ILL_FNCT, "Not connected.");
    return OK;
}

static const v2_track_po *po_to_me(K *k, uint8_t status)
{
    uint8_t i;
    if (k->t == NULL || !k->tx->have_track)
        return NULL;
    for (i = k->tx->trk.npo; i-- > 0;)
        if (mine(k, k->tx->trk.po[i].to) && k->tx->trk.po[i].status == status)
            return &k->tx->trk.po[i];
    return NULL;
}

static const v2_track_po *po_from_me(K *k)
{
    uint8_t i;
    if (k->t == NULL || !k->tx->have_track)
        return NULL;
    for (i = k->tx->trk.npo; i-- > 0;)
        if (mine(k, k->tx->trk.po[i].from) && k->tx->trk.po[i].status == V2_PO_PENDING)
            return &k->tx->trk.po[i];
    return NULL;
}

static const char *point_out(K *k, uint64_t to)
{
    if (k->have_ub)
        return fail(k, NAS_E_ILL_TRK, "A block has no target to point out.");
    if (to == 0)
        return fail(k, NAS_E_ILL_POS, "Nobody works that position.");
    if (nas_mine(k->e, to, 0))
        return fail(k, NAS_E_ILL_POS, "That position is this one.");
    return sent(k, nas_send_pointout(k->e, to, k->t->session));
}

static const char *po_accept(K *k, const v2_track_po *po)
{
    if (nas_send_atc_data_to(k->e, V2_ATC_POINTOUT_ACCEPT, po->from, k->t->session, NULL) != 0)
        return fail(k, NAS_E_ILL_FNCT, "Not connected.");
    ns_tcp_mark(k->e, k->ti, k->t, 0, 1);
    return OK;
}

/* Another aircraft squawking this one's code. */
typedef struct {
    uint64_t self;
    uint16_t code;
    int dup;
} dup_ctx;

static void dup_one(void *ctx, v2c_aircraft *a)
{
    dup_ctx *d = ctx;
    if (a->session != d->self && a->kind == V2_ROLE_PILOT && a->m.disc.xpdr_mode != V2_XPDR_STANDBY &&
        a->m.disc.xpdr_code == d->code)
        d->dup = 1;
}

static int duplicate(K *k)
{
    dup_ctx d;
    d.self = k->t->session;
    d.code = k->t->m.disc.xpdr_code;
    d.dup = 0;
    if (k->t->m.disc.xpdr_mode == V2_XPDR_STANDBY || k->e->c == NULL)
        return 0;
    v2c_each(k->e->c, dup_one, &d);
    return d.dup;
}

/* A click with nothing typed. */
static const char *click(K *k)
{
    const v2_track_po *po;
    const nas_track *t;
    trk r;
    uint8_t i;
    if (k->have_ub)
        return k->ub.u.handoff_to != 0 ? handoff_answer(k) : OK;
    t = &k->tx->trk;
    if (k->tx->have_track && (mine(k, t->handoff_to) || (mine(k, t->owner) && t->handoff_to != 0)))
        return handoff_answer(k);
    if ((po = po_from_me(k)) != NULL)
        return sent(k, nas_send_atc_data_to(k->e, V2_ATC_POINTOUT_RECALL, po->to, k->t->session, NULL));
    if ((po = po_to_me(k, V2_PO_PENDING)) != NULL)
        return po_accept(k, po);
    trk_get(k, &r);
    /* a forced quick look at our TCP: seen */
    if (k->ti >= 0) {
        char id[NAS_FQL_ID];
        copy_str(id, sizeof id, k->a->tcp[k->ti].id);
        for (i = 0; i < r.r.nfql; i++)
            if (strcmp(r.r.fql[i], id) == 0) {
                memmove(r.r.fql[i], r.r.fql[i + 1], (size_t)(r.r.nfql - i - 1u) * sizeof r.r.fql[0]);
                r.r.nfql--;
                return trk_put(k, &r);
            }
    }
    if (ours(k)) {
        uint16_t sq = k->t->m.disc.xpdr_code;
        /* the code squawked is not the one assigned: assign it */
        if (k->t->m.disc.xpdr_mode != V2_XPDR_STANDBY && t->beacon <= 07777u && sq != t->beacon) {
            char code[5];
            (void)nas_dec(code, sizeof code, nas_code_decimal(sq), 4);
            return sent(k, nas_send_atc_data(k->e, V2_ATC_BEACON, k->t->session, code));
        }
        /* a duplicate code: acknowledged while it squawks it */
        if (duplicate(k) && r.r.dup_ok != (int32_t)sq) {
            r.r.dup_ok = sq;
            return trk_put(k, &r);
        }
    }
    return OK;
}

/* ---- data block fields ------------------------------------------------------------------------- */

static const char *scratchpad(K *k, int which, const char *entry)
{
    trk r;
    char cur[16], out[16];
    if (entry[0] && !nas_sx_scratchpad_ok(entry, k->a->fac[k->sf].allow4))
        return fail(k, NAS_E_FORMAT, "Not a scratchpad.");
    if (k->have_ub) {
        if (!ub_ours(k))
            return fail(k, NAS_E_ILL_TRK, "The block is not ours.");
        copy_str(which ? k->ub.u.sp2 : k->ub.u.sp1, sizeof k->ub.u.sp1, entry);
        return ub_put(k);
    }
    trk_get(k, &r);
    copy_str(cur, sizeof cur, k->tx->have_track ? (which ? k->tx->trk.scratchpad2 : k->tx->trk.scratchpad) : "");
    nas_sp_undo(&r.r, which, cur, entry, out, sizeof out);
    if (trk_put(k, &r) != OK)
        return NAS_E_ILL_FNCT;
    if (which)
        return sent(k, nas_send_atc_data(k->e, V2_ATC_SCRATCHPAD2, k->t->session, out));
    return sent(k, nas_sp1_write(k->e, k->t, out));
}

static const char *temp_alt(K *k, int alt)
{
    char ft[12];
    if (k->have_ub) {
        if (!ub_ours(k))
            return fail(k, NAS_E_ILL_TRK, "The block is not ours.");
        k->ub.u.temp_alt = (int16_t)(alt ? alt : -1);
        return ub_put(k);
    }
    (void)nas_dec(ft, sizeof ft, (long long)alt * 100, 0);
    return sent(k, nas_send_atc_data(k->e, V2_ATC_TEMP_ALT, k->t->session, ft));
}

static const char *reported_alt(K *k, int alt)
{
    trk r;
    if (k->have_ub)
        return fail(k, NAS_E_ILL_TRK, "A block has no target.");
    trk_get(k, &r);
    if (k->t->m.disc.xpdr_mode != V2_XPDR_STANDBY && !r.r.modec_off)
        return fail(k, NAS_E_ILL_FNCT, "The target reports its altitude (Mode C).");
    r.r.rep_alt = (int16_t)(alt ? alt : -1);
    return trk_put(k, &r);
}

static int plan_msg(K *k, const char *label, v2_msg *m)
{
    v2c_aircraft *a = nas_find_name(k->e, label);
    const nas_plan *p;
    if (is_pilot(a) && acx(a)->fp != NULL)
        return v2_msg_decode(slice_make((const char *)acx(a)->fp, acx(a)->fp_len), m) == V2_MSG_OK;
    p = nas_plan_by_label(k->e, label);
    return p != NULL && v2_msg_decode(slice_make((const char *)p->msg, p->len), m) == V2_MSG_OK;
}

static const char *target_label(const K *k) { return k->have_ub ? k->ub.u.aid : acx(k->t)->name; }

/* The plan's altitude for hundreds of feet, keeping a VFR plan's form. */
static void alt_text(int alt, char out[16])
{
    (void)nas_dec(out, 16, (long long)alt * 100, 0);
}

static const char *requested_alt(K *k, int alt, int show)
{
    nas_plan_fields pp;
    char ft[16];
    v2_msg m;
    if (!plan_msg(k, target_label(k), &m))
        return fail(k, NAS_E_NO_FLIGHT, "No flight plan.");
    memset(&pp, 0, sizeof pp);
    alt_text(alt, ft);
    pp.alt = ft;
    if (nas_plan_patch(k->e, target_label(k), &pp) != 0)
        return fail(k, NAS_E_ILL_FNCT, "The amendment was refused.");
    if (show && !k->have_ub) {
        trk r;
        trk_get(k, &r);
        r.r.req_shown = 1;
        return trk_put(k, &r);
    }
    return OK;
}

/* The plan's aircraft field with its type (and equipment suffix) changed. */
static void retype(const char *old, const char *type, const char *equip, char *out, size_t cap)
{
    nas_equip q;
    const char *p;
    buf b;
    nas_equip_parse(old, &q);
    p = q.type[0] ? strstr(old, q.type) : NULL;
    buf_init(&b, 96);
    if (p == NULL) {
        buf_put(&b, type, strlen(type));
        if (equip[0]) {
            buf_put(&b, "/", 1);
            buf_put(&b, equip, 1);
        }
    } else {
        const char *after = p + strlen(q.type);
        buf_put(&b, old, (size_t)(p - old));
        buf_put(&b, type, strlen(type));
        if (equip[0] && after[0] == '/' && after[1] && (after[2] == '\0' || after[2] == '/')) {
            /* FAA form: the suffix after the type */
            buf_put(&b, "/", 1);
            buf_put(&b, equip, 1);
            after += 2;
        } else if (equip[0] && after[0] == '\0') {
            buf_put(&b, "/", 1);
            buf_put(&b, equip, 1);
        }
        buf_put(&b, after, strlen(after));
    }
    copy_slice(out, cap, slice_make((const char *)b.p, b.len));
    buf_free(&b);
}

static const char *set_type(K *k, const char *label, const char *type, const char *equip)
{
    nas_plan_fields pp;
    char old[65] = "", ac[96];
    v2_msg m;
    if (!plan_msg(k, label, &m))
        return fail(k, NAS_E_NO_FLIGHT, "No flight plan.");
    copy_slice(old, sizeof old, m.u.fp.plan.aircraft);
    retype(old, type, equip, ac, sizeof ac);
    memset(&pp, 0, sizeof pp);
    pp.aircraft = ac;
    return nas_plan_patch(k->e, label, &pp) == 0 ? OK : fail(k, NAS_E_ILL_FNCT, "The amendment was refused.");
}

static const char *set_code(K *k, int code)
{
    char c[5];
    if (k->have_ub)
        return fail(k, NAS_E_ILL_TRK, "A block has no target.");
    (void)nas_dec(c, sizeof c, nas_code_decimal((uint16_t)code), 4);
    return sent(k, nas_send_atc_data(k->e, V2_ATC_BEACON, k->t->session, c));
}

static const char *toggle(K *k, int what)
{
    trk r;
    if (k->have_ub)
        return fail(k, NAS_E_ILL_TRK, "A block has no target.");
    trk_get(k, &r);
    switch (what) {
    case NAS_SX_MODEC: r.r.modec_off = (uint8_t)!r.r.modec_off; break;
    case NAS_SX_CA: r.r.ca_off = (uint8_t)!r.r.ca_off; break;
    case NAS_SX_SPC: r.r.spcs = (uint16_t)(r.r.spcs ^ k->x.spc); break;
    default: r.r.gleader = (uint8_t)k->x.leader; break;
    }
    return trk_put(k, &r);
}

/* Forced quick look: the TCPs named (or all open ones) see the full block. */
static const char *quick_look(K *k)
{
    trk r;
    int i, all = k->x.all;
    if (k->have_ub)
        return fail(k, NAS_E_ILL_TRK, "A block has no target.");
    if (!ours(k))
        return fail(k, NAS_E_ILL_TRK, "The track is not ours.");
    trk_get(k, &r);
    if (all) {
        ns_consol c;
        size_t j;
        r.r.nfql = 0;
        if (ns_consol_build(k->e, k->sf, &c) == 0)
            for (j = 0; j < k->a->ntcp && r.r.nfql < NAS_FQL_MAX; j++)
                if (k->a->tcp[j].fac == k->sf && (int)j != k->ti && c.open[j])
                    copy_str(r.r.fql[r.r.nfql++], NAS_FQL_ID, k->a->tcp[j].id);
        ns_consol_free(&c);
        return trk_put(k, &r);
    }
    for (i = 0; i < k->x.ntcp; i++) {
        int ti = tcp_named(k, k->x.tcps[i]);
        uint8_t j;
        if (ti < 0)
            return fail(k, NAS_E_ILL_POS, "No such TCP.");
        for (j = 0; j < r.r.nfql; j++)
            if (strcmp(r.r.fql[j], k->a->tcp[ti].id) == 0)
                break;
        if (j < r.r.nfql) {
            /* named again: off */
            memmove(r.r.fql[j], r.r.fql[j + 1], (size_t)(r.r.nfql - j - 1u) * sizeof r.r.fql[0]);
            r.r.nfql--;
        } else if (r.r.nfql < NAS_FQL_MAX) {
            copy_str(r.r.fql[r.r.nfql++], NAS_FQL_ID, k->a->tcp[ti].id);
        }
    }
    return trk_put(k, &r);
}

/* ** alone: take a point-out as a handoff, or quick-look our own TCP. */
static const char *starstar(K *k)
{
    const v2_track_po *po;
    if (k->have_ub)
        return fail(k, NAS_E_ILL_TRK, "A block has no target.");
    if ((po = po_to_me(k, V2_PO_PENDING)) != NULL && k->tx->trk.owner != 0) {
        uint64_t owner = k->tx->trk.owner, from = po->from;
        if (nas_send_atc_data_to(k->e, V2_ATC_POINTOUT_ACCEPT, from, k->t->session, NULL) != 0 ||
            nas_send_handoff(k->e, V2_HANDOFF_REQUEST, k->me, k->t->session) != 0 ||
            nas_send_handoff(k->e, V2_HANDOFF_ACCEPT, owner, k->t->session) != 0)
            return fail(k, NAS_E_ILL_FNCT, "Not connected.");
        nas_sec_took(k->e, k->sec, k->t->session);
        return OK;
    }
    if (!ours(k) || k->ti < 0)
        return fail(k, NAS_E_ILL_TRK, "The track is not ours.");
    copy_str(k->x.tcps[0], sizeof k->x.tcps[0], k->a->tcp[k->ti].id);
    {
        trk r;
        uint8_t j;
        trk_get(k, &r);
        for (j = 0; j < r.r.nfql; j++)
            if (strcmp(r.r.fql[j], k->a->tcp[k->ti].id) == 0)
                return OK;
        if (r.r.nfql < NAS_FQL_MAX)
            copy_str(r.r.fql[r.r.nfql++], NAS_FQL_ID, k->a->tcp[k->ti].id);
        return trk_put(k, &r);
    }
}

static const char *unable(K *k)
{
    const v2_track_po *po = po_to_me(k, V2_PO_PENDING);
    if (po == NULL)
        return fail(k, NAS_E_ILL_TRK, "No point-out to this position.");
    return sent(k, nas_send_atc_data_to(k->e, V2_ATC_POINTOUT_REJECT, po->from, k->t->session, NULL));
}

static const char *voice(K *k)
{
    char v[2];
    if (k->have_ub)
        return fail(k, NAS_E_ILL_TRK, "A block has no target.");
    v[0] = (char)(k->x.voice - 'A' + 'a');
    v[1] = '\0';
    return sent(k, nas_send_atc_data(k->e, V2_ATC_VOICE_TYPE, k->t->session, v));
}

/* ---- implied compound commands ------------------------------------------------------------------ */

static const char *implied_compound(K *k, int *done)
{
    const nas_artcc *a = k->a;
    const char *plan = ns_config_plan(k->e, k->sf, k->ti >= 0 && k->a->tcp[k->ti].terminal[0] ? k->a->tcp[k->ti].terminal : "");
    char dep[9] = "", dest[9] = "", route[1024] = "", fix[8];
    int ft, departure;
    size_t i;
    v2_msg m;
    *done = 0;
    if (k->t == NULL || k->cmd->type != NAS_SC_IMPLIED || k->cmd->text[0] == '\0')
        return OK;
    for (i = 0; i < a->nicc; i++)
        if (a->icc[i].fac == k->sf && strcmp(a->icc[i].cmd, k->cmd->text) == 0)
            break;
    if (i == a->nicc || !plan_msg(k, k->tx->name, &m))
        return OK;
    copy_slice(dep, sizeof dep, m.u.fp.plan.dep);
    copy_slice(dest, sizeof dest, m.u.fp.plan.dest);
    copy_slice(route, sizeof route, m.u.fp.plan.route);
    ft = ns_flight_type(k->e, k->sf, dep, dest);
    departure = ft == NAS_FT_DEPARTURE;
    ns_coord_fix(k->e, k->sf, route, departure, fix);
    for (i = 0; i < a->nicc; i++) {
        const nas_icc *c = &a->icc[i];
        trk r;
        if (c->fac != k->sf || strcmp(c->cmd, k->cmd->text) != 0)
            continue;
        if (c->plan[0] && strcmp(c->plan, plan) != 0)
            continue;
        if (c->ftype != NAS_FT_ANY && c->ftype != 0 && c->ftype != ft)
            continue;
        if ((c->exit[0] && (!departure || strcmp(c->exit, fix) != 0)) ||
            (c->entry[0] && (ft != NAS_FT_ARRIVAL || strcmp(c->entry, fix) != 0)))
            continue;
        *done = 1;
        if (c->has_sp1 && nas_sp1_write(k->e, k->t, c->sp1) != 0)
            return fail(k, NAS_E_ILL_FNCT, "Not connected.");
        if (c->has_sp2 && nas_send_atc_data(k->e, V2_ATC_SCRATCHPAD2, k->t->session, c->sp2) != 0)
            return fail(k, NAS_E_ILL_FNCT, "Not connected.");
        if (c->global_leader) {
            trk_get(k, &r);
            r.r.gleader = (uint8_t)c->global_leader;
            if (trk_put(k, &r) != OK)
                return NAS_E_ILL_FNCT;
        }
        if (c->local_leader && k->ti >= 0) {
            nas_stars_shared st;
            nas_rec_tail tail;
            ns_tcp_state(k->e, k->a->tcp[k->ti].id, k->tx, &st, &tail);
            st.leader = (uint8_t)c->local_leader;
            if (ns_tcp_state_put(k->e, &st, k->t, &tail) != 0)
                return fail(k, NAS_E_ILL_FNCT, "Not connected.");
        }
        return OK;
    }
    return OK;
}

/* ---- flight plans ------------------------------------------------------------------------------- */

static void readout(K *k, const char *label)
{
    nas *e = k->e;
    char l1[96], l2[96], l3[40], code[8] = "";
    const char *lines[3];
    v2_msg m;
    v2c_aircraft *a = nas_find_name(e, label);
    nas_equip q;
    char eq[65], dep[9], dest[9], alt[17];
    nas_stars_tcp t;
    buf *b;
    if (k->ti < 0 || !nas_can_call(e->owner) || !plan_msg(k, label, &m))
        return;
    if (is_pilot(a) && acx(a)->have_track && acx(a)->trk.beacon <= 07777u)
        (void)nas_dec(code, sizeof code, nas_code_decimal(acx(a)->trk.beacon), 4);
    copy_slice(eq, sizeof eq, m.u.fp.plan.aircraft);
    nas_equip_parse(eq, &q);
    copy_slice(dep, sizeof dep, m.u.fp.plan.dep);
    copy_slice(dest, sizeof dest, m.u.fp.plan.dest);
    copy_slice(alt, sizeof alt, m.u.fp.plan.alt);
    nas_cat(l1, sizeof l1, label, " ", q.type, " ", code, (const char *)NULL);
    nas_cat(l2, sizeof l2, dep, " ", dest, " ", alt, (const char *)NULL);
    copy_slice(l3, sizeof l3, m.u.fp.plan.route);
    lines[0] = l1;
    lines[1] = l2;
    lines[2] = l3;
    ns_tcp_rec(k->a, k->ti, &t);
    b = nas_call(e->owner, "ReceiveStarsReadoutArea", 1);
    nas_put_stars_readout(b, &t, lines, l3[0] ? 3u : 2u);
    nas_call_send(e->owner);
}

/* A code for an aircraft in view, from our banks, unless it has one. */
static void issue_code(K *k, const char *label)
{
    v2c_aircraft *a = nas_find_name(k->e, label);
    if (is_pilot(a) && (!acx(a)->have_track || acx(a)->trk.beacon > 07777u))
        (void)nas_code_request(k->e, NULL, a->session, slice_cstr(""), "");
}

static const char *flight_data(K *k)
{
    const nas_sx *x = &k->x;
    v2_msg m;
    int have = plan_msg(k, x->aid, &m);
    int fields = x->has_code || x->has_sp1 || x->has_sp2 || x->type[0] || x->has_alt || x->rules;
    v2c_aircraft *a = nas_find_name(k->e, x->aid);
    nas_plan_fields pp;
    char ft[16], ac[96], old[65] = "";
    if (have && !fields) {
        readout(k, x->aid);
        if (k->e->active && strcmp(k->e->role, "Observer") != 0)
            issue_code(k, x->aid);
        return OK;
    }
    if (!k->e->active || strcmp(k->e->role, "Observer") == 0 || (k->sec != NULL && !k->sec->active))
        return fail(k, NAS_E_NOT_ACTIVE, "The position is not active.");
    if (a != NULL && !is_pilot(a))
        return fail(k, NAS_E_FORMAT, "That callsign is a controller.");
    memset(&pp, 0, sizeof pp);
    pp.create = 1;
    if (x->has_alt) {
        alt_text(x->alt, ft);
        pp.alt = ft;
    }
    if (x->rules)
        pp.rules = x->rules == 'E' ? "I" : "V";
    if (x->rules == 'P') {
        char h[4];
        (void)nas_dec(h, sizeof h, x->has_alt ? x->alt : 0, 3);
        nas_cat(ft, sizeof ft, "OTP/", h, (const char *)NULL);
        pp.alt = ft;
    }
    if (!have && !x->rules)
        pp.rules = "V";
    if (x->type[0]) {
        if (have)
            copy_slice(old, sizeof old, m.u.fp.plan.aircraft);
        retype(old, x->type, x->equip, ac, sizeof ac);
        pp.aircraft = ac;
    }
    if (nas_plan_patch(k->e, x->aid, &pp) != 0)
        return fail(k, NAS_E_ILL_FNCT, "The plan was refused.");
    if (is_pilot(a)) {
        if (x->has_code) {
            char c[5];
            (void)nas_dec(c, sizeof c, nas_code_decimal((uint16_t)x->code), 4);
            (void)nas_send_atc_data(k->e, V2_ATC_BEACON, a->session, c);
        } else if (!have) {
            issue_code(k, x->aid);
        }
        if (x->has_sp1)
            (void)nas_sp1_write(k->e, a, x->val);
        if (x->has_sp2)
            (void)nas_send_atc_data(k->e, V2_ATC_SCRATCHPAD2, a->session, x->val2);
    } else {
        /* an unsupported block of it takes the scratchpads */
        size_t i = 0;
        ns_unsup b;
        while (ns_unsup_by_aid(k->e, x->aid, &i, &b) == 0)
            if (b.u.owner != 0 && nas_mine(k->e, b.u.owner, 0) && (x->has_sp1 || x->has_sp2)) {
                ub_take(k, &b);
                if (x->has_sp1)
                    copy_str(k->ub.u.sp1, sizeof k->ub.u.sp1, x->val);
                if (x->has_sp2)
                    copy_str(k->ub.u.sp2, sizeof k->ub.u.sp2, x->val2);
                (void)ub_put(k);
                k->have_ub = 0;
                break;
            }
    }
    if (!fields)
        readout(k, x->aid);
    return OK;
}

static const char *vfr_plan(K *k)
{
    const nas_sx *x = &k->x;
    nas_plan_fields pp;
    v2c_aircraft *a = nas_find_name(k->e, x->aid);
    char ac[16], ft[16];
    v2_msg m;
    int have = plan_msg(k, x->aid, &m);
    if (a != NULL && !is_pilot(a))
        return fail(k, NAS_E_FORMAT, "That callsign is a controller.");
    memset(&pp, 0, sizeof pp);
    pp.create = 1;
    pp.rules = "V";
    pp.dest = x->dest;
    if (x->dep[0])
        pp.dep = x->dep;
    nas_cat(ac, sizeof ac, x->type, x->equip[0] ? "/" : "", x->equip, (const char *)NULL);
    pp.aircraft = ac;
    if (x->has_alt) {
        alt_text(x->alt, ft);
        pp.alt = ft;
    }
    if (nas_plan_patch(k->e, x->aid, &pp) != 0)
        return fail(k, NAS_E_ILL_FNCT, "The plan was refused.");
    if (!have)
        issue_code(k, x->aid);
    return OK;
}

/* ---- unsupported data blocks ----------------------------------------------------------------- */

/* A block of ours for aid at a place, with the data it starts with. */
static const char *put_block(K *k, const char *aid, double lat, double lon, const char *sp1, const char *sp2, int temp)
{
    nas_unsuprec u;
    char id[NAS_FREC_KEY_MAX + 1], hex[17], seq[12];
    memset(&u, 0, sizeof u);
    copy_str(u.aid, sizeof u.aid, aid);
    u.lat = lat;
    u.lon = lon;
    u.owner = k->me;
    copy_str(u.owner_label, sizeof u.owner_label, k->e->callsign);
    copy_str(u.sp1, sizeof u.sp1, sp1);
    copy_str(u.sp2, sizeof u.sp2, sp2);
    u.temp_alt = (int16_t)(temp > 0 ? temp : -1);
    u.at_ms = nas_net_ms(k->e);
    nas_hex64(hex, k->me);
    (void)nas_dec(seq, sizeof seq, ++k->e->stars.unsup_seq, 0);
    nas_cat(id, sizeof id, "u", hex + 8, "-", seq, (const char *)NULL);
    return ns_unsup_put(k->e, k->a->fac[k->sf].id, id, &u) == 0 ? OK : fail(k, NAS_E_ILL_FNCT, "Not connected.");
}

static const char *new_block(K *k)
{
    v2c_aircraft *a = nas_find_name(k->e, k->x.aid);
    nas_plan_fields pp;
    v2_msg m;
    if (a != NULL && !is_pilot(a))
        return fail(k, NAS_E_FORMAT, "That callsign is a controller.");
    if (!plan_msg(k, k->x.aid, &m)) {
        memset(&pp, 0, sizeof pp);
        pp.create = 1;
        pp.rules = "V";
        if (nas_plan_patch(k->e, k->x.aid, &pp) != 0)
            return fail(k, NAS_E_ILL_FNCT, "The plan was refused.");
    }
    return put_block(k, k->x.aid, k->cmd->click[0].lat, k->cmd->click[0].lon, "", "", 0);
}

static const char *reposition(K *k)
{
    const nas_sx *x = &k->x;
    v2c_aircraft *dst;
    if (x->act == NAS_SX_RPOS_LOC && !k->have_ub) {
        /* an associated track's block to a place: the block is unsupported
         * now, and the track is no longer controlled */
        const nas_track *t = &k->tx->trk;
        const char *err;
        if (!ours(k))
            return fail(k, NAS_E_ILL_TRK, "The track is not ours.");
        err = put_block(k, k->tx->name, k->cmd->click[1].lat, k->cmd->click[1].lon, t->scratchpad, t->scratchpad2,
                        t->temp_alt ? (int)(t->temp_alt / 100u) : 0);
        if (err != NULL)
            return err;
        if (take_from_coworker(k) != 0 || nas_send_atc_data(k->e, V2_ATC_DROP_TRACK, k->t->session, NULL) != 0)
            return fail(k, NAS_E_ILL_FNCT, "Not connected.");
        return OK;
    }
    if (x->act == NAS_SX_RPOS_LOC) {
        if (!ub_ours(k))
            return fail(k, NAS_E_ILL_TRK, "The block is not ours.");
        k->ub.u.lat = k->cmd->click[1].lat;
        k->ub.u.lon = k->cmd->click[1].lon;
        return ub_put(k);
    }
    if (x->act == NAS_SX_RPOS_TRACK) {
        /* the first click is the block (or coasting track), the second the track */
        dst = nas_find_id(k->e, k->cmd->click[1].track);
        if (!k->have_ub && !k->have_coast)
            return fail(k, NAS_E_ILL_TRK, "Only a block moves onto a track.");
    } else {
        /* F2 FLID: FLID's block (or coasting track) onto the clicked track */
        size_t i = 0;
        ns_unsup b;
        char aid[16];
        dst = k->t;
        if (!ns_flid_aid(k->e, x->flid, aid))
            return fail(k, NAS_E_NO_FLIGHT, "No such flight.");
        if (ns_unsup_by_aid(k->e, aid, &i, &b) == 0) {
            ub_take(k, &b);
        } else if (ns_coast_by_aid(k->e, aid, k->co_id, &k->co, k->co_fac)) {
            k->have_coast = 1;
        } else {
            return fail(k, NAS_E_NO_FLIGHT, "No such block.");
        }
    }
    if (!is_pilot(dst))
        return fail(k, NAS_E_ILL_TRK, "No target there.");
    if (k->have_coast) {
        if (!co_ours(k))
            return fail(k, NAS_E_ILL_TRK, "The coasting track is not ours.");
        return co_join(k, dst);
    }
    if (!ub_ours(k))
        return fail(k, NAS_E_ILL_TRK, "The block is not ours.");
    return ub_join(k, dst);
}

/* ---- consolidation ------------------------------------------------------------------------------ */

static const char *consolidate(K *k)
{
    const char *fac = k->a->fac[k->sf].id;
    char key[24];
    if (k->x.act == NAS_SX_CONSOL_SELF) {
        if (k->ti < 0)
            return fail(k, NAS_E_ILL_POS, "This position has no TCP.");
        tcp_text(k, k->ti, key);
        if (nas_frec_get(k->e, fac, NAS_FK_STARS_CONSOL, key) != NULL)
            nas_frec_del(k->e, fac, NAS_FK_STARS_CONSOL, key);
        return OK;
    } else {
        int recv = tcp_named(k, k->x.tcps[0]), send = tcp_named(k, k->x.tcps[1]);
        nas_consolrec cr;
        ns_consol c;
        uint64_t rs, ss;
        buf b;
        int rc;
        if (recv < 0 || send < 0 || recv == send)
            return fail(k, NAS_E_ILL_POS, "No such TCP.");
        if (ns_consol_build(k->e, k->sf, &c) != 0)
            return fail(k, NAS_E_ILL_FNCT, "Out of memory.");
        rs = ns_consol_session(&c, recv);
        ss = ns_consol_session(&c, send);
        ns_consol_free(&c);
        if (rs == 0)
            return fail(k, NAS_E_ILL_POS, "Nobody works the receiving TCP.");
        if (!nas_mine(k->e, rs, 0) && !nas_mine(k->e, ss, 0))
            return fail(k, NAS_E_ILL_POS, "Neither TCP is worked here.");
        memset(&cr, 0, sizeof cr);
        tcp_text(k, recv, cr.to);
        cr.basic = (uint8_t)!k->x.all;
        tcp_text(k, send, key);
        buf_init(&b, 64);
        nas_put_consolrec(&b, &cr);
        rc = nas_rec_put(k->e, fac, NAS_FK_STARS_CONSOL, key, 0, &b);
        buf_free(&b);
        return rc == 0 ? OK : fail(k, NAS_E_ILL_FNCT, "Not connected.");
    }
}

/* ---- handoffs by keyboard ----------------------------------------------------------------------- */

typedef struct {
    K *k;
    nas_geo c;
    double best;
    v2c_aircraft *found;
} near_ctx;

static void near_one(void *ctx, v2c_aircraft *a)
{
    near_ctx *n = ctx;
    nas_ac *x = acx(a);
    double d;
    v2_pose p;
    if (!is_pilot(a) || !x->have_track || x->trk.handoff_to == 0 || !nas_mine(n->k->e, x->trk.handoff_to, a->session))
        return;
    if (v2c_pose(n->k->e->c, a, nas_now(n->k->e), &p) != 0)
        return;
    d = nas_dist_nm(n->c.lat, n->c.lon, (double)p.lat * (360.0 / 4294967296.0) - 90.0,
                    (double)(int32_t)p.lon * (360.0 / 4294967296.0));
    if (n->found == NULL || d < n->best) {
        n->found = a;
        n->best = d;
    }
}

static const char *accept_nearest(K *k)
{
    near_ctx n;
    int range;
    memset(&n, 0, sizeof n);
    n.k = k;
    nas_position_view(k->a, k->pos, &n.c, &range);
    if (k->e->c != NULL)
        v2c_each(k->e->c, near_one, &n);
    if (n.found == NULL)
        return fail(k, NAS_E_NO_FLIGHT, "No handoff waits for this position.");
    k->t = n.found;
    k->tx = acx(n.found);
    return handoff_answer(k);
}

/* ---- the command -------------------------------------------------------------------------------- */

/* The target: the clicked track or block, else the FLID typed. */
static const char *target(K *k)
{
    const nas_stars_cmd *cmd = k->cmd;
    if (cmd->click[0].has_track) {
        ns_unsup b;
        k->t = nas_find_id(k->e, cmd->click[0].track);
        if (is_pilot(k->t)) {
            k->tx = acx(k->t);
            return OK;
        }
        k->t = NULL;
        if (ns_unsup_get(k->e, cmd->click[0].track, &b)) {
            ub_take(k, &b);
            return OK;
        }
        if (ns_coast_get(k->e, cmd->click[0].track, &k->co, k->co_fac)) {
            copy_str(k->co_id, sizeof k->co_id, cmd->click[0].track);
            k->have_coast = 1;
            return OK;
        }
        return fail(k, NAS_E_ILL_TRK, "The track is gone.");
    }
    if (k->x.flid[0]) {
        char aid[16];
        size_t i = 0;
        ns_unsup b;
        if (!ns_flid_aid(k->e, k->x.flid, aid))
            return fail(k, NAS_E_NO_FLIGHT, "No such flight.");
        k->t = nas_find_name(k->e, aid);
        if (is_pilot(k->t)) {
            k->tx = acx(k->t);
            return OK;
        }
        k->t = NULL;
        if (ns_unsup_by_aid(k->e, aid, &i, &b) == 0) {
            ub_take(k, &b);
            return OK;
        }
        if (ns_coast_by_aid(k->e, aid, k->co_id, &k->co, k->co_fac)) {
            k->have_coast = 1;
            return OK;
        }
        return fail(k, NAS_E_NO_FLIGHT, "No such flight.");
    }
    return fail(k, NAS_E_NO_FLIGHT, "No flight named.");
}

static int is_list(void *ctx, const char *id)
{
    K *k = ctx;
    return nas_artcc_list(k->a, k->sf, id) != NULL;
}

static int needs_target(int act)
{
    switch (act) {
    case NAS_SX_UNSUP:
    case NAS_SX_HO_NEAREST:
    case NAS_SX_FDATA:
    case NAS_SX_VFR:
    case NAS_SX_CONSOL_SELF:
    case NAS_SX_CONSOL:
    case NAS_SX_COORD:
    case NAS_SX_COORD_AUTO:
    case NAS_SX_CLEAR_PREVIEW: return 0;
    default: return 1;
    }
}

static const char *run(K *k)
{
    nas_sx_in in;
    const char *err;
    int done;
    memset(&in, 0, sizeof in);
    in.type = k->cmd->type;
    in.text = k->cmd->text;
    in.click_track = k->cmd->click[0].has_track;
    in.click_loc = k->cmd->click[0].has_loc && !k->cmd->click[0].has_track;
    in.click2_track = k->cmd->click[1].has_track;
    in.click2_loc = k->cmd->click[1].has_loc && !k->cmd->click[1].has_track;
    in.allow4 = k->a->fac[k->sf].allow4;
    in.is_list = is_list;
    in.ctx = k;
    if ((err = nas_sx_parse(&in, &k->x)) != NULL)
        return fail(k, err, "Not a command this display knows.");
    if (k->x.act == NAS_SX_CLEAR_PREVIEW)
        return OK; /* the preview area is the client's */
    if (k->x.act == NAS_SX_FDATA && k->cmd->type == NAS_SC_FLIGHT_DATA)
        return flight_data(k);
    if (!k->e->active || strcmp(k->e->role, "Observer") == 0 || (k->sec != NULL && !k->sec->active))
        return fail(k, NAS_E_NOT_ACTIVE, "The position is not active.");
    if (needs_target(k->x.act) && !(k->x.act == NAS_SX_TERM && k->x.all) &&
        (err = target(k)) != NULL)
        return err;
    if (k->have_coast) {
        /* a coasting track has no target: it is dropped, or its block moves
         * onto its target when that is back */
        switch (k->x.act) {
        case NAS_SX_CLICK: return OK;
        case NAS_SX_INIT: return initiate(k);
        case NAS_SX_TERM: return terminate(k);
        case NAS_SX_RPOS_FLID:
        case NAS_SX_RPOS_TRACK: return reposition(k);
        default: return fail(k, NAS_E_ILL_TRK, "The track is coasting: no target.");
        }
    }
    if ((err = implied_compound(k, &done)) != NULL || done)
        return err;
    switch (k->x.act) {
    case NAS_SX_CLICK: return click(k);
    case NAS_SX_HANDOFF: {
        uint64_t to = receiver(k, 0);
        if (to == 0 && k->x.also_sp)
            return scratchpad(k, 0, k->x.val);
        return handoff(k, to);
    }
    case NAS_SX_POINTOUT: return point_out(k, receiver(k, 1));
    case NAS_SX_UNABLE: return k->have_ub ? fail(k, NAS_E_ILL_TRK, "No point-out.") : unable(k);
    case NAS_SX_STARSTAR: return starstar(k);
    case NAS_SX_FQL: return quick_look(k);
    case NAS_SX_SP1: return scratchpad(k, 0, k->x.val);
    case NAS_SX_SP2: return scratchpad(k, 1, k->x.val);
    case NAS_SX_REPALT: return reported_alt(k, k->x.alt);
    case NAS_SX_TEMPALT: return temp_alt(k, k->x.alt);
    case NAS_SX_REQALT: return requested_alt(k, k->x.alt, k->cmd->type == NAS_SC_IMPLIED);
    case NAS_SX_CODE: return set_code(k, k->x.code);
    case NAS_SX_TYPE: return set_type(k, target_label(k), k->x.type, k->x.equip);
    case NAS_SX_SPC:
    case NAS_SX_MODEC:
    case NAS_SX_CA:
    case NAS_SX_GLEADER: return toggle(k, k->x.act);
    case NAS_SX_ASSOC:
        if (k->have_ub || strcmp(k->tx->name, k->x.aid) != 0) {
            if (k->x.also_sp)
                return scratchpad(k, 0, k->x.val);
            return fail(k, NAS_E_ILL_FNCT, "The flight plan is another aircraft's.");
        }
        if (k->tx->fp == NULL && nas_plan_by_label(k->e, k->t->label) == NULL)
            return fail(k, NAS_E_NO_FLIGHT, "The track has no flight plan.");
        if ((err = initiate(k)) != NULL)
            return err;
        if (k->x.has_code)
            return set_code(k, k->x.code);
        /* no code typed: the one squawked is the assigned code */
        if (k->t->m.disc.xpdr_mode != V2_XPDR_STANDBY && (!k->tx->have_track || k->tx->trk.beacon != k->t->m.disc.xpdr_code))
            return set_code(k, k->t->m.disc.xpdr_code);
        return OK;
    case NAS_SX_UNSUP: return new_block(k);
    case NAS_SX_INIT: return (err = initiate_checked(k)) != NULL ? err : initiate(k);
    case NAS_SX_TERM: return k->x.all ? terminate_all(k) : terminate(k);
    case NAS_SX_HO_ANSWER: return handoff_answer(k);
    case NAS_SX_HO_NEAREST: return accept_nearest(k);
    case NAS_SX_FDATA: return flight_data(k);
    case NAS_SX_VFR: return vfr_plan(k);
    case NAS_SX_VOICE: return voice(k);
    case NAS_SX_RPOS_FLID:
    case NAS_SX_RPOS_LOC:
    case NAS_SX_RPOS_TRACK: return reposition(k);
    case NAS_SX_CONSOL_SELF:
    case NAS_SX_CONSOL: return consolidate(k);
    case NAS_SX_COORD:
    case NAS_SX_COORD_AUTO: return ns_coord_command(k->e, k->sec, &k->x, &k->log);
    default: return fail(k, NAS_E_ILL_FNCT, "Not a command this display knows.");
    }
}

void nas_stars_command(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r)
{
    nas_stars_cmd cmd;
    K k;
    const char *err;
    buf *b;
    memset(&k, 0, sizeof k);
    if (nas_read_stars_cmd(r, &cmd) != 0) {
        nas_fail(c, inv, method, "Malformed command.");
        return;
    }
    k.e = e;
    k.c = c;
    k.cmd = &cmd;
    k.me = e->c ? v2c_session(e->c) : 0;
    k.a = art(e);
    k.sec = nas_sec_by_sector(e, cmd.facility, cmd.has_subset, cmd.subset, cmd.sector);
    k.pos = k.sec != NULL ? k.sec->pos : e->pos;
    k.sf = k.a != NULL && k.pos != NULL ? nas_artcc_stars_facility(k.a, k.pos->fac) : -1;
    k.ti = k.a != NULL ? ns_tcp_of_pos(k.a, k.pos) : -1;
    if (e->owner != c || e->state != NAS_S_ONLINE)
        err = "NOT CONNECTED";
    else if (k.sf < 0)
        err = fail(&k, NAS_E_ILL_FNCT, "This position has no STARS facility.");
    else
        err = run(&k);
    if (err != NULL)
        log_debug("nas: STARS command %d \"%s\": %s%s%s", cmd.type, cmd.text, err, k.log ? ": " : "",
                  k.log ? k.log : "");
    b = nas_hub_begin_result(c->h, inv);
    nas_put_stars_result(b, err, err ? (k.log ? k.log : err) : NULL);
    nas_hub_send(c->h);
}
