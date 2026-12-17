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
 *   the change, or, for a controller with no engine, by the ARTCC's leader.
 * - CID: ERAM computer ids, unique in the ARTCC. The leader gives one to
 *   every plan of the ARTCC; an engine that shows a plan the leader has not
 *   numbered within a few seconds numbers it itself. Ten records (by first
 *   digit) hold them; a lost write leaves a plan without an id, and the
 *   next pass numbers it again.
 * - Plan activation (DM, auto-track, departure), and auto-tracking: each
 *   position's airport list is a record; when a flight departs a listed
 *   airport, the engine of the lowest controlling session on such a
 *   position activates its plan and starts its track.
 */
#include "nas/internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "atc/starsgeo.h"

#define CID_PASS_US 1000000ull       /* the computer id pass */
#define CID_GRACE_US 3000000ull      /* how long a plan waits for the leader's id */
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

typedef struct {
    nas_cidrec d[10];
    uint8_t dirty[10];
    unsigned char used[3600];
} cid_table;

static int cid_index(const char *cid)
{
    static const char ALNUM[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    const char *p;
    if (strlen(cid) != 3 || cid[0] < '0' || cid[0] > '9' || cid[1] < '0' || cid[1] > '9' || cid[2] == '\0' ||
        (p = strchr(ALNUM, cid[2])) == NULL)
        return -1;
    return (cid[0] - '0') * 360 + (cid[1] - '0') * 36 + (int)(p - ALNUM);
}

static void cid_key(int d, char key[5])
{
    key[0] = 'C';
    key[1] = 'I';
    key[2] = 'D';
    key[3] = (char)('0' + d);
    key[4] = '\0';
}

static cid_table *cid_load(nas *e)
{
    const nas_artcc *a = art(e);
    cid_table *t;
    int d;
    if (a == NULL || (t = calloc(1, sizeof *t)) == NULL)
        return NULL;
    for (d = 0; d < 10; d++) {
        char key[5];
        const nas_frec *r;
        size_t i;
        cid_key(d, key);
        r = nas_frec_get(e, a->id, NAS_FK_CID, key);
        if (r == NULL || nas_read_cidrec(slice_make((const char *)r->val, r->len), &t->d[d]) != 0) {
            memset(&t->d[d], 0, sizeof t->d[d]);
            continue;
        }
        for (i = 0; i < t->d[d].n; i++) {
            int k = cid_index(t->d[d].e[i].cid);
            if (k >= 0 && k / 360 == d)
                t->used[k] = 1;
        }
    }
    return t;
}

/* The lowest id a callsign holds ("" none). */
static const char *cid_find(const cid_table *t, const char *label)
{
    const char *best = "";
    int d;
    size_t i;
    for (d = 0; d < 10; d++)
        for (i = 0; i < t->d[d].n; i++)
            if (strcmp(t->d[d].e[i].callsign, label) == 0 && (best[0] == '\0' || strcmp(t->d[d].e[i].cid, best) < 0))
                best = t->d[d].e[i].cid;
    return best;
}

const char *nas_cid_of(nas *e, const char *label)
{
    static char out[4];
    cid_table *t = cid_load(e);
    out[0] = '\0';
    if (t != NULL) {
        copy_str(out, sizeof out, cid_find(t, label));
        free(t);
    }
    return out;
}

static void cid_drop(cid_table *t, int d, size_t i)
{
    int k = cid_index(t->d[d].e[i].cid);
    if (k >= 0)
        t->used[k] = 0;
    t->d[d].e[i] = t->d[d].e[--t->d[d].n];
    t->dirty[d] = 1;
}

/* Bytes a decade's record takes (about: its entries as MessagePack). */
static size_t cid_bytes(const nas_cidrec *r)
{
    size_t i, n = 16;
    for (i = 0; i < r->n; i++)
        n += 1u + 4u + 1u + strlen(r->e[i].callsign);
    return n + r->tail.len;
}

static int cid_take(cid_table *t, const char *label)
{
    unsigned s = nas_cid_start(label), i;
    for (i = 0; i < 3600u; i++) {
        unsigned k = (s + i) % 3600u;
        int d = (int)(k / 360u);
        nas_cid_ent *x;
        if (t->used[k] || t->d[d].n >= NAS_CID_DECADE ||
            cid_bytes(&t->d[d]) + 6u + strlen(label) > V2_FACDATA_VALUE_MAX)
            continue;
        x = &t->d[d].e[t->d[d].n++];
        nas_cid_text(k, x->cid);
        copy_str(x->callsign, sizeof x->callsign, label);
        t->used[k] = 1;
        t->dirty[d] = 1;
        return 0;
    }
    return -1;
}

/* Every plan's id as the records say; the plans whose id changed are shown
 * again. */
static void cid_apply(nas *e)
{
    cid_table *t = cid_load(e);
    size_t i;
    if (t == NULL)
        return;
    for (i = 0; i < e->pl.n; i++)
        nas_plan_set_cid(e, &e->pl.p[i], cid_find(t, e->pl.p[i].label));
    free(t);
}

static void cid_pass(nas *e, uint64_t now)
{
    const nas_artcc *a = art(e);
    cid_table *t;
    int leader, d;
    size_t i;
    if (a == NULL || e->state != NAS_S_ONLINE || e->self == 0 || (t = cid_load(e)) == NULL)
        return;
    leader = nas_artcc_leader(e) == e->self;
    if (leader) {
        /* NAS data of plans without their aircraft (DM before it came),
         * kept while the plan is */
        char gone[8][NAS_FREC_KEY_MAX + 1];
        size_t ng = 0, j;
        for (j = 0; j < nas_frec_count(e) && ng < 8; j++) {
            const nas_frec *r = nas_frec_at(e, j);
            if (r->kind == NAS_FK_NAS_TRACK && r->subject == 0 && strcmp(r->fac, a->id) == 0 &&
                nas_plan_by_label(e, r->key) == NULL)
                copy_str(gone[ng++], sizeof gone[0], r->key);
        }
        for (j = 0; j < ng; j++)
            nas_frec_del(e, a->id, NAS_FK_NAS_TRACK, gone[j]);
        /* ids of plans that are gone, and second ids of one callsign */
        for (d = 0; d < 10; d++)
            for (i = 0; i < t->d[d].n;) {
                const nas_cid_ent *x = &t->d[d].e[i];
                if (nas_plan_by_label(e, x->callsign) == NULL || strcmp(cid_find(t, x->callsign), x->cid) != 0)
                    cid_drop(t, d, i);
                else
                    i++;
            }
    }
    for (i = 0; i < e->pl.n; i++) {
        nas_plan *p = &e->pl.p[i];
        int want = leader ? (p->shown[0] || nas_plan_in_scope(e, p))
                          : (p->shown[0] && p->cid_wait != 0 && now >= p->cid_wait + CID_GRACE_US);
        if (want && p->label[0] && cid_find(t, p->label)[0] == '\0')
            (void)cid_take(t, p->label);
    }
    for (d = 0; d < 10; d++) {
        char key[5];
        buf b;
        if (!t->dirty[d])
            continue;
        cid_key(d, key);
        buf_init(&b, 8192);
        nas_put_cidrec(&b, &t->d[d]);
        if (nas_rec_put(e, a->id, NAS_FK_CID, key, 0, &b) != 0)
            log_warn("nas: %s: computer ids %s were not written", e->callsign, key);
        buf_free(&b);
    }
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

/* A scratchpad from a controller with no engine: the ERAM fourth line takes
 * in what it holds (headings and speeds in their common forms; cleared,
 * the item it held). 1 if r changed. */
static int absorb(nas_trackrec *r, const char *before, const char *after)
{
    nas_eram_hsf h;
    int changed = 0;
    copy_str(h.heading, sizeof h.heading, r->heading);
    copy_str(h.speed, sizeof h.speed, r->speed);
    copy_str(h.text, sizeof h.text, r->text);
    if (after[0]) {
        nas_eram_hsf_apply(&h, before, after);
    } else if (before[0]) {
        /* cleared: the item goes if the fourth line shows that one */
        char v[8];
        int k = nas_eram_hsf_class(before, v, sizeof v);
        if ((k == NAS_HSF_HEADING && strcmp(v, h.heading) == 0) || (k == NAS_HSF_SPEED && strcmp(v, h.speed) == 0) ||
            (k == NAS_HSF_TEXT && strcmp(before, h.text) == 0))
            nas_eram_hsf_apply(&h, before, after);
    }
    if (strcmp(h.heading, r->heading) != 0 || strcmp(h.speed, r->speed) != 0 || strcmp(h.text, r->text) != 0) {
        copy_str(r->heading, sizeof r->heading, h.heading);
        copy_str(r->speed, sizeof r->speed, h.speed);
        copy_str(r->text, sizeof r->text, h.text);
        changed = 1;
    }
    /* the scratchpad is theirs now, not the fourth line's */
    if (r->pad[0]) {
        r->pad[0] = '\0';
        r->pad_under[0] = '\0';
        changed = 1;
    }
    return changed;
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
    if (!nas_acts_for(e, t->writer))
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
    if (strcmp(before->scratchpad, t->scratchpad) != 0 && t->writer != e->self)
        change |= absorb(&r, before->scratchpad, t->scratchpad);
    if (change)
        (void)nas_trk_put(e, a->label, a->session, &r);
}

static void v_bind(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    if (!is_pilot(a))
        return;
    if (a->have_state && !x->sh.seen) {
        x->sh.seen = 1;
        x->sh.airborne = (uint8_t)airborne(a);
    }
    /* a scratchpad set before any engine saw the target */
    if (x->have_track && x->trk.scratchpad[0] && e->state == NAS_S_ONLINE && e->self != 0 &&
        nas_acts_for(e, x->trk.writer) && x->trk.writer != e->self) {
        nas_trackrec r;
        if (!nas_trk_get(e, a->label, &r) && absorb(&r, "", x->trk.scratchpad))
            (void)nas_trk_put(e, a->label, a->session, &r);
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

static uint64_t v_poll(nas *e, uint64_t now)
{
    static const uint64_t never = UINT64_MAX;
    if (e->c == NULL || e->state != NAS_S_ONLINE)
        return never;
    if (e->sh_next_cid == 0 || now >= e->sh_next_cid) {
        if (e->sh_next_cid != 0)
            cid_pass(e, now);
        e->sh_next_cid = now + CID_PASS_US;
    }
    return e->sh_next_cid;
}



const nas_view_hooks nas_shared_view = {v_bind, NULL, v_state, v_track, NULL, NULL, NULL, v_poll};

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
    case NAS_FK_CID: {
        const nas_artcc *a = art(e);
        if (a != NULL && strcmp(r->fac, a->id) == 0)
            cid_apply(e);
        break;
    }
    default: break;
    }
}
