/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* What controllers share about tracks and plans beyond the v2 track, as
 * shared facility records (nasrec.h):
 *
 * - NAS_TRACK: per target, in the ARTCC's channel. An engine writes its own
 *   ARTCC's copy; engines of the ARTCC and its neighbours read every copy
 *   they subscribe to and take the newest (network time), except the local
 *   interim altitude, which stays in its ARTCC. A command writes it at the
 *   engine that ran it. What a track change implies (the scratchpad was
 *   cleared, a handoff was accepted, a plaintext controller's scratchpad
 *   holds a heading) is written by the engine of the controller who made
 *   the change, or, for a controller with no engine, by the server's
 *   automation (src/v2srv/eramauto.c).
 * - CID: ERAM computer ids, unique in the ARTCC, given by the server's
 *   automation to every plan the ARTCC works with; ten records (by first
 *   digit) hold them, and the engine shows what they say.
 * - Plan activation (DM, auto-track, departure), and auto-tracking: each
 *   position's airport list is a record; when a flight departs a listed
 *   airport, the server's automation activates its plan and starts its
 *   track for the lowest controlling session on such a position.
 */
#include "nas/internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "atc/starsgeo.h"

#define DEPART_NM 3.0                /* a departure is airborne this close to its airport */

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
    const char *label;
    v2c_aircraft *found;
} label_ctx;

static void label_one(void *ctx, v2c_aircraft *a)
{
    label_ctx *k = ctx;
    if (k->found == NULL && acx(a) != NULL && strcmp(a->label, k->label) == 0)
        k->found = a;
}

v2c_aircraft *nas_find_label(nas *e, const char *label)
{
    label_ctx k;
    if (e->c == NULL || label == NULL || label[0] == '\0')
        return NULL;
    k.label = label;
    k.found = NULL;
    v2c_each(e->c, label_one, &k);
    return k.found;
}

int nas_rec_put(nas *e, const char *fac, uint8_t kind, const char *key, uint64_t subject, const buf *v)
{
    const nas_frec *r = nas_frec_get(e, fac, kind, key);
    if (v->err || v->len > V2_FACDATA_VALUE_MAX)
        return -1;
    if (r != NULL && r->subject == subject && r->len == v->len && memcmp(r->val, v->p, v->len) == 0)
        return 0;
    return nas_frec_put(e, fac, kind, key, subject, v->p, v->len);
}

/* ---- NAS_TRACK ------------------------------------------------------------------------ */

/* The copies of the record, one per ARTCC that wrote it, as one
 * (nas_trk_fold). */
int nas_trk_get(nas *e, const char *label, nas_trackrec *out)
{
    const nas_artcc *a = art(e);
    size_t i;
    nas_trk_fold f;
    nas_trk_fold_init(&f);
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        nas_trackrec t;
        if (r->kind != NAS_FK_NAS_TRACK || strcmp(r->key, label) != 0 ||
            nas_read_trackrec(slice_make((const char *)r->val, r->len), &t) != 0)
            continue;
        nas_trk_fold_add(&f, &t, r->writer, a != NULL && strcmp(r->fac, a->id) == 0);
    }
    return nas_trk_fold_end(&f, out);
}

/* The newest copy of the record; its fourth line from the copy that changed
 * that last, so a write of other fields from a view that had not seen the
 * change yet (an automation pass) does not undo it. */
int nas_trk_put(nas *e, const char *label, uint64_t subject, nas_trackrec *r)
{
    const nas_artcc *a = art(e);
    nas_trackrec cur;
    buf b;
    int rc, have = nas_trk_get(e, label, &cur);
    if (a == NULL || label == NULL || label[0] == '\0')
        return -1;
    nas_trk_stamp_hsf(have ? &cur : NULL, r, nas_net_ms(e));
    if (have && nas_trackrec_same(&cur, r)) {
        /* the newest copy says it already; ours too? */
        const nas_frec *own = nas_frec_get(e, a->id, NAS_FK_NAS_TRACK, label);
        nas_trackrec mine;
        if (own != NULL && nas_read_trackrec(slice_make((const char *)own->val, own->len), &mine) == 0 &&
            mine.at_ms == cur.at_ms)
            return 0;
    }
    r->at_ms = nas_net_ms(e);
    if (r->at_ms == 0)
        r->at_ms = 1;
    buf_init(&b, 512);
    nas_put_trackrec(&b, r);
    rc = nas_rec_put(e, a->id, NAS_FK_NAS_TRACK, label, subject, &b);
    buf_free(&b);
    return rc;
}

/* ---- airports --------------------------------------------------------------------------- */

int nas_same_airport(nas *e, const char *x, const char *y) { return nas_navdata_same_airport(&e->nav, x, y); }

/* ---- plan activation -------------------------------------------------------------------- */

static int airborne(const v2c_aircraft *a) { return a != NULL && a->have_state && !(a->m.flags & V2_MF_ON_GROUND); }

int nas_plan_activated(nas *e, v2c_aircraft *a, const char *label, const char *dep)
{
    nas_trackrec r;
    if (airborne(a))
        return 1;
    return nas_trk_get(e, label, &r) && r.act_dep[0] && nas_same_airport(e, r.act_dep, dep);
}

int nas_plan_activate(nas *e, const char *label, uint64_t subject, const char *dep)
{
    nas_trackrec r;
    (void)nas_trk_get(e, label, &r);
    if (r.act_dep[0] && nas_same_airport(e, r.act_dep, dep))
        return 0;
    copy_str(r.act_dep, sizeof r.act_dep, dep[0] ? dep : "?");
    return nas_trk_put(e, label, subject, &r);
}

/* ---- computer ids ----------------------------------------------------------------------- */

/* The server gives them (src/v2srv/eramauto.c): the ARTCC's ten CID
 * records say which plan has which. */
static nas_cid_table *cid_load(nas *e)
{
    const nas_artcc *a = art(e);
    nas_cid_table *t;
    int d;
    if (a == NULL || (t = calloc(1, sizeof *t)) == NULL)
        return NULL;
    for (d = 0; d < 10; d++) {
        char key[5];
        const nas_frec *r;
        slice v;
        nas_cid_key(d, key);
        r = nas_frec_get(e, a->id, NAS_FK_CID, key);
        v = r ? slice_make((const char *)r->val, r->len) : slice_cstr("");
        nas_cid_table_load(t, d, r ? &v : NULL);
    }
    return t;
}

const char *nas_cid_of(nas *e, const char *label)
{
    static char out[4];
    nas_cid_table *t = cid_load(e);
    out[0] = '\0';
    if (t != NULL) {
        copy_str(out, sizeof out, nas_cid_table_find(t, label));
        free(t);
    }
    return out;
}

/* Every plan's id as the records say; the plans whose id changed are shown
 * again. */
static void cid_apply(nas *e)
{
    nas_cid_table *t = cid_load(e);
    size_t i;
    if (t == NULL)
        return;
    for (i = 0; i < e->pl.n; i++)
        nas_plan_set_cid(e, &e->pl.p[i], nas_cid_table_find(t, e->pl.p[i].label));
    free(t);
}

/* ---- auto-tracking ------------------------------------------------------------------------ */

static int same_cb(void *ctx, const char *x, const char *y) { return nas_same_airport(ctx, x, y); }

/* Is a target airborne near the departure airport of its plan? */
static int departing(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    v2_msg m;
    char dep[9];
    const nas_airport *ap;
    v2_pose p;
    if (!airborne(a) || x->fp == NULL || e->c == NULL ||
        v2_msg_decode(slice_make((const char *)x->fp, x->fp_len), &m) != V2_MSG_OK)
        return 0;
    copy_slice(dep, sizeof dep, m.u.fp.plan.dep);
    ap = dep[0] ? nas_navdata_airport(&e->nav, dep) : NULL;
    if (ap == NULL || !ap->has_loc)
        return dep[0] != '\0';
    if (v2c_pose(e->c, a, nas_now(e), &p) != 0)
        return 0;
    return nas_geo_nm((double)p.lat * (360.0 / 4294967296.0) - 90.0, (double)(int32_t)p.lon * (360.0 / 4294967296.0),
                      ap->loc.lat, ap->loc.lon) <= DEPART_NM;
}

/* The server's automation gives a departure's track to the controller whose
 * position auto-tracks its airport (src/v2srv/atcauto.c); taken on one of
 * this controller's secondary positions, it is owned there. */
static void autotrack_secondary(nas *e, v2c_aircraft *a)
{
    const nas_artcc *art_ = art(e);
    nas_ac *x = acx(a);
    v2_msg m;
    char dep[9];
    size_t i, k;
    if (art_ == NULL || x->fp == NULL || v2_msg_decode(slice_make((const char *)x->fp, x->fp_len), &m) != V2_MSG_OK)
        return;
    copy_slice(dep, sizeof dep, m.u.fp.plan.dep);
    for (k = 0; dep[0] && k < 2; k++) {
        /* the primary position first: it takes precedence */
        for (i = 0; i < (k == 0 ? 1u : (size_t)NAS_SEC_MAX); i++) {
            const nas_pos *p = k == 0 ? e->pos : (e->sec[i].active ? e->sec[i].pos : NULL);
            const nas_frec *r;
            nas_autorec ar;
            uint8_t q;
            if (p == NULL || (r = nas_frec_get(e, art_->id, NAS_FK_AUTOTRACK, p->id)) == NULL ||
                nas_read_autorec(slice_make((const char *)r->val, r->len), &ar) != 0)
                continue;
            for (q = 0; q < ar.n; q++)
                if (nas_same_airport(e, ar.apt[q], dep)) {
                    nas_sec_took(e, k == 0 ? NULL : &e->sec[i], a->session);
                    return;
                }
        }
    }
}

void nas_autotrack_call(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r)
{
    const nas_artcc *a = art(e);
    uint32_t n, m, i;
    char pos[NAS_ID_MAX + 1], ids[NAS_AUTOTRACK_MAX][9];
    const char *list[NAS_AUTOTRACK_MAX];
    nas_autorec ar;
    const nas_frec *rec;
    buf *b;
    if (mp_read_array(r, &n) != 0 || n < 2 || mp_read_cstr(r, pos, sizeof pos) != 0 || mp_read_array(r, &m) != 0) {
        nas_fail(c, inv, method, "Malformed request.");
        return;
    }
    if (m > NAS_AUTOTRACK_MAX) {
        nas_fail(c, inv, method, "Too many airports.");
        return;
    }
    for (i = 0; i < m; i++)
        if (mp_read_cstr(r, ids[i], sizeof ids[i]) != 0) {
            nas_fail(c, inv, method, "Invalid airport id.");
            return;
        } else {
            list[i] = ids[i];
        }
    if (e->owner != c || e->state != NAS_S_ONLINE || a == NULL) {
        nas_fail(c, inv, method, "Start a session first.");
        return;
    }
    if (strcmp(e->role, "Observer") == 0) {
        nas_fail(c, inv, method, "Observers cannot do that.");
        return;
    }
    if (nas_artcc_position(a, pos) == NULL) {
        nas_fail(c, inv, method, "No such position.");
        return;
    }
    rec = nas_frec_get(e, a->id, NAS_FK_AUTOTRACK, pos);
    if (rec == NULL || nas_read_autorec(slice_make((const char *)rec->val, rec->len), &ar) != 0)
        memset(&ar, 0, sizeof ar);
    if (m > 0) {
        buf v;
        if (nas_autorec_apply(&ar, list, m, same_cb, e) != 0) {
            nas_fail(c, inv, method, "Invalid airport id.");
            return;
        }
        buf_init(&v, 512);
        nas_put_autorec(&v, &ar);
        if (nas_rec_put(e, a->id, NAS_FK_AUTOTRACK, pos, 0, &v) != 0) {
            buf_free(&v);
            nas_fail(c, inv, method, "The list could not be kept.");
            return;
        }
        buf_free(&v);
    }
    b = nas_hub_begin_result(c->h, inv);
    mp_array(b, ar.n);
    for (i = 0; i < ar.n; i++)
        mp_str(b, ar.apt[i]);
    nas_hub_send(c->h);
}

/* ---- what track changes imply ------------------------------------------------------------- */

int nas_sp1_write(nas *e, v2c_aircraft *a, const char *text)
{
    nas_trackrec r;
    int have = nas_trk_get(e, a->label, &r), change = 0;
    if (have && r.pad[0]) {
        r.pad[0] = r.pad_under[0] = '\0';
        change = 1;
    }
    if (text[0] == '\0' && !r.sp1_cleared) {
        r.sp1_cleared = 1;
        change = 1;
    }
    if (change && nas_trk_put(e, a->label, a->session, &r) != 0)
        return -1;
    return nas_send_atc_data(e, V2_ATC_SCRATCHPAD, a->session, text);
}

static void v_track(nas *e, v2c_aircraft *a, const nas_track *before)
{
    nas_ac *x = acx(a);
    const nas_track *t;
    nas_trackrec r;
    int change = 0;
    if (!is_pilot(a) || !x->have_track || e->state != NAS_S_ONLINE)
        return;
    t = &x->trk;
    if (strcmp(before->scratchpad, t->scratchpad) == 0 && before->owner == t->owner)
        return;
    /* a departure the server's automation gave this controller */
    if (before->owner == 0 && t->owner == e->self && e->self != 0 && departing(e, a))
        autotrack_secondary(e, a);
    /* what a change implies for the NAS data: this client's own changes
     * (the server works it out for controllers whose client keeps none) */
    if (t->writer != e->self || e->self == 0)
        return;
    (void)nas_trk_get(e, a->label, &r);
    /* scratchpad 1 (as STARS shows it) was cleared */
    if (nas_sp1_visible(before->scratchpad, &r)[0] && !nas_sp1_visible(t->scratchpad, &r)[0] && !r.sp1_cleared) {
        r.sp1_cleared = 1;
        change = 1;
    }
    /* a handoff was accepted */
    if (before->owner != 0 && t->owner != 0 && t->owner != before->owner && before->handoff_to == t->owner) {
        r.ho_from = before->owner;
        r.ho_to = t->owner;
        r.ho_at_ms = nas_net_ms(e);
        r.ho_forced = 0;
        change = 1;
    } else if (before->owner != 0 && t->owner != 0 && t->owner != before->owner) {
        /* taken without a handoff (a /OK take, or IT on a track someone
         * has): from another position, the forced handoff ERAM marks */
        const char *l1 = "", *l2 = "";
        const nas_pos *p1 = nas_pos_of_t(e, before->owner, a->session, before->owner_label, &l1);
        const nas_pos *p2 = nas_pos_of_t(e, t->owner, a->session, t->owner_label, &l2);
        if (p1 == NULL || p1 != p2) {
            r.ho_from = before->owner;
            r.ho_to = t->owner;
            r.ho_at_ms = nas_net_ms(e);
            r.ho_forced = 1;
            change = 1;
        }
    }
    if (change)
        (void)nas_trk_put(e, a->label, a->session, &r);
}

static void v_bind(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    (void)e;
    if (!is_pilot(a))
        return;
    if (a->have_state && !x->sh.seen) {
        x->sh.seen = 1;
        x->sh.airborne = (uint8_t)airborne(a);
    }
}

/* On the ground or airborne (a plan's status changes as it lifts off). */
static void v_state(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    (void)e;
    if (!is_pilot(a))
        return;
    x->sh.seen = 1;
    x->sh.airborne = (uint8_t)airborne(a);
}

const nas_view_hooks nas_shared_view = {v_bind, NULL, v_state, v_track, NULL, NULL, NULL, NULL};

/* ---- records changed -------------------------------------------------------------------------- */

void nas_shared_frec(nas *e, const nas_frec *r, int del)
{
    (void)del;
    switch (r->kind) {
    case NAS_FK_NAS_TRACK: {
        v2c_aircraft *a = nas_find_label(e, r->key);
        if (a != NULL)
            nas_track_refresh(e, a);
        nas_plan_refresh_label(e, r->key);
        break;
    }
    case NAS_FK_PLAN_CODE:
        nas_plan_refresh_label(e, r->key);
        break;
    case NAS_FK_CID: {
        const nas_artcc *a = art(e);
        if (a != NULL && strcmp(r->fac, a->id) == 0)
            cid_apply(e);
        break;
    }
    default: break;
    }
}
