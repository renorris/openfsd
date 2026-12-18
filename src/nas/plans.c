/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Flight plans: every plan of the network the engine hears of, by subject.
 *
 * The server sends every controller each plan filed or amended, with its
 * aircraft's callsign, and (to engines) the plans it keeps for aircraft not
 * connected and a WITHDRAWN when a plan ends. The client is shown the plans
 * of its ARTCC (departing or arriving at one of its airports, or made by
 * one of its controllers) and those of every aircraft in view; a pilot's
 * own VFR plan only while the aircraft is in view. The client knows a plan
 * by its aircraft id, so there is one plan per callsign: a plan kept for a
 * callsign gives way to the aircraft's own when it connects, keeping its
 * computer id.
 */
#include "nas/internal.h"

#include <stdlib.h>
#include <string.h>

#include "core/log.h"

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

static nas_ac *acx(const v2c_aircraft *a) { return a ? (nas_ac *)a->user : NULL; }
static const nas_artcc *art(const nas *e) { return e->artcc_i >= 0 ? &e->artcc[e->artcc_i] : NULL; }

static nas_plan *by_subject(nas *e, uint64_t subject)
{
    size_t i;
    for (i = 0; i < e->pl.n; i++)
        if (e->pl.p[i].subject == subject)
            return &e->pl.p[i];
    return NULL;
}

const nas_plan *nas_plan_by_label(nas *e, const char *label)
{
    size_t i;
    for (i = 0; i < e->pl.n; i++)
        if (strcmp(e->pl.p[i].label, label) == 0)
            return &e->pl.p[i];
    return NULL;
}

static v2c_aircraft *in_view(nas *e, uint64_t subject)
{
    v2c_aircraft *a = e->c && subject && subject != e->pl.leaving ? v2c_find_session(e->c, subject) : NULL;
    return a != NULL && a->kind == V2_ROLE_PILOT && acx(a) != NULL ? a : NULL;
}

/* An airport of this ARTCC (FAA or ICAO id, by NavData; else by the
 * facility data's internal airports). */
static int our_airport(nas *e, const char *id)
{
    const nas_artcc *a = art(e);
    const nas_airport *ap;
    if (a == NULL || id[0] == '\0')
        return 0;
    ap = nas_navdata_airport(&e->nav, id);
    if (ap != NULL)
        return strcmp(ap->artcc, a->id) == 0;
    return nas_artcc_internal_airport(a, 0, id);
}

/* A pilot's own VFR plan: not shown (only its remarks are, through
 * GetVfrFlightPlanRemarks). */
static int network_vfr(const nas_plan *p) { return p->vfr && p->from == p->subject; }

static int in_scope(nas *e, const nas_plan *p, v2c_aircraft *a)
{
    const nas_artcc *ar = art(e);
    size_t i;
    if (network_vfr(p))
        return 0;
    if (a != NULL || nas_eram_has_record_track(e, p->label))
        return 1; /* in view, or its ERAM track is kept apart from it */
    if (ar != NULL) {
        const nas_frec *f = nas_frec_get(e, ar->id, NAS_FK_PLAN_TRANSFER, p->label);
        if (f && f->subject == p->subject && !f->stale) {
            char id[17];
            nas_hex64(id, p->subject);
            if (slice_eq_cstr(slice_make((const char *)f->val, f->len), id))
                return 1;
        }
    }
    if (our_airport(e, p->dep) || our_airport(e, p->dest))
        return 1;
    for (i = 0; ar != NULL && i < e->ps.n; i++)
        if (e->ps.e[i].session == p->from && strcmp(e->ps.e[i].artcc, ar->id) == 0)
            return 1; /* made or changed by a controller of the ARTCC */
    return 0;
}


static void put_plan(nas *e, const nas_plan *pl, v2c_aircraft *a, buf *b)
{
    nas_ac *x = acx(a);
    v2_msg m;
    nas_fp f;
    nas_sector_spec ab;
    char alt[17], dep[9], dest[9], alt_apt[9], equip[65], pid[16], cs[CS_BUF];
    char route[2049], rmk[1025];
    const v2_plan *p;
    memset(&f, 0, sizeof f);
    if (v2_msg_decode(slice_make((const char *)pl->msg, pl->len), &m) != V2_MSG_OK)
        return;
    p = &m.u.fp.plan;
    copy_slice(alt, sizeof alt, p->alt);
    copy_slice(dep, sizeof dep, p->dep);
    copy_slice(dest, sizeof dest, p->dest);
    copy_slice(alt_apt, sizeof alt_apt, p->alternate);
    copy_slice(equip, sizeof equip, p->aircraft);
    f.aircraft_id = pl->shown;
    f.cid = pl->ecid;
    f.status = nas_plan_activated(e, a, pl->label, dep) ? "Active" : "Proposed";
    if (x != NULL && x->have_track && x->trk.beacon <= 07777u) {
        f.has_beacon = 1;
        f.beacon = x->trk.beacon;
        if (x->trk.beacon_by != 0) {
            nas_sector_spec_of(e, x->trk.beacon_by, &ab, cs);
            f.assigned_by = &ab;
        }
    } else if (x == NULL && art(e) != NULL) {
        /* not in view or not connected: the code the server keeps with the plan */
        const nas_frec *r = nas_frec_get(e, art(e)->id, NAS_FK_PLAN_CODE, pl->label);
        nas_plancoderec pc;
        if (r != NULL && nas_read_plancoderec(slice_make((const char *)r->val, r->len), &pc) == 0 &&
            pc.code <= 07777u) {
            f.has_beacon = 1;
            f.beacon = pc.code;
            if (pc.by != 0) {
                nas_sector_spec_of(e, pc.by, &ab, cs);
                f.assigned_by = &ab;
            }
        }
    }
    f.equipment = equip;
    f.speed = nas_int_of(p->tas);
    f.altitude = alt;
    f.dep = dep;
    f.dest = dest;
    f.alternate = alt_apt;
    /* shown without DCT, speed and level changes, item 18 indicators */
    nas_route_clean(p->route, route, sizeof route);
    nas_remarks_clean(p->remarks, rmk, sizeof rmk);
    f.route = slice_cstr(route);
    f.remarks = slice_cstr(rmk);
    f.etd = nas_int_of(p->dep_time);
    f.atd = nas_int_of(p->act_dep_time);
    f.hrs = nas_int_of(p->hrs_enroute);
    f.mins = nas_int_of(p->min_enroute);
    f.fuel_hrs = nas_int_of(p->hrs_fuel);
    f.fuel_mins = nas_int_of(p->min_fuel);
    if (a != NULL) {
        (void)nas_dec(pid, sizeof pid, (long long)a->cid, 0);
        f.pilot_name = a->real_name[0] ? a->real_name : NULL;
        f.pilot_id = a->cid ? pid : NULL;
    }
    f.received_s = pl->at;
    nas_tdls_plan(e, pl->subject, &f);
    nas_put_flight_plan(b, &f);
    if (x != NULL)
        copy_str(x->status, sizeof x->status, f.status);
}

static int can_push(nas *e) { return nas_can_call(e->owner) && e->state == NAS_S_ONLINE; }

static void send_change(nas *e, const nas_plan *p, v2c_aircraft *a, const char *deleted)
{
    nas_conn *c = e->owner;
    size_t i;
    if (!can_push(e))
        return;
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, "FlightPlans") != 0)
            continue;
        b = nas_call(c, deleted ? "DeleteFlightPlans" : "ReceiveFlightPlans", 2);
        nas_topic_put(b, &c->subs[i]);
        mp_array(b, 1);
        if (deleted)
            mp_str(b, deleted);
        else
            put_plan(e, p, a, b);
        nas_call_send(c);
    }
}

static int plan_active(nas *e, const nas_plan *p, v2c_aircraft *a)
{
    v2_msg m;
    char dep[9];
    if (v2_msg_decode(slice_make((const char *)p->msg, p->len), &m) != V2_MSG_OK)
        return 0;
    copy_slice(dep, sizeof dep, m.u.fp.plan.dep);
    return nas_plan_activated(e, a, p->label, dep);
}

/* Show, update or take back one plan, as its scope says. */
static void show(nas *e, nas_plan *p, int changed)
{
    v2c_aircraft *a = in_view(e, p->subject);
    const char *name = a != NULL ? acx(a)->name : p->label;
    if (!in_scope(e, p, a) || name[0] == '\0') {
        if (p->shown[0]) {
            send_change(e, NULL, NULL, p->shown);
            p->shown[0] = '\0';
        }
        return;
    }
    if (p->shown[0] && strcmp(p->shown, name) != 0) {
        send_change(e, NULL, NULL, p->shown);
        p->shown[0] = '\0';
    }
    if (p->shown[0] && !changed)
        return;
    copy_str(p->shown, sizeof p->shown, name);
    p->active = (uint8_t)plan_active(e, p, a);
    send_change(e, p, a, NULL);
}

static void to_aircraft(nas *e, const nas_plan *p, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    uint8_t *copy;
    (void)e;
    if (x == NULL)
        return;
    memcpy(x->ecid, p->ecid, sizeof x->ecid);
    if (network_vfr(p)) {
        /* not taken in: the aircraft has no plan */
        free(x->fp);
        x->fp = NULL;
        x->fp_len = 0;
        return;
    }
    if ((copy = malloc(p->len)) == NULL)
        return;
    memcpy(copy, p->msg, p->len);
    free(x->fp);
    x->fp = copy;
    x->fp_len = p->len;
    x->fp_at = p->at;
}

static void drop_at(nas *e, size_t i, int tell)
{
    nas_plan gone = e->pl.p[i];
    e->pl.p[i] = e->pl.p[--e->pl.n];
    if (tell && gone.shown[0])
        send_change(e, NULL, NULL, gone.shown);
    free(gone.msg);
}

v2c_aircraft *nas_plan_on_msg(nas *e, const v2_msg *m)
{
    const v2_flight_plan *fp = &m->u.fp;
    v2c_aircraft *a = in_view(e, fp->subject);
    char label[V2_LABEL_MAX + 1];
    nas_plan *p;
    size_t i, len;
    uint8_t *copy;
    buf b;
    if (fp->subject == 0)
        return NULL;
    if (fp->op == V2_FP_WITHDRAWN) {
        for (i = 0; i < e->pl.n; i++)
            if (e->pl.p[i].subject == fp->subject) {
                drop_at(e, i, 1);
                break;
            }
        return NULL;
    }
    copy_slice(label, sizeof label, fp->label);
    if (label[0] == '\0' && a != NULL)
        copy_str(label, sizeof label, a->label);
    if (label[0] == '\0')
        return NULL; /* an older server, about an aircraft not in view */
    buf_init(&b, V2_MSG_MAX);
    if (v2_msg_encode(&b, m) != V2_MSG_OK || b.err || (copy = malloc(b.len)) == NULL) {
        buf_free(&b);
        return NULL;
    }
    memcpy(copy, b.p, b.len);
    len = b.len;
    buf_free(&b);
    p = by_subject(e, fp->subject);
    if (p == NULL) {
        char shown_as[LNK_NAME_MAX + 1] = "";
        /* Another plan for the callsign (kept for it before it connected):
         * this one takes its place (and its computer id, the callsign's). */
        for (i = 0; i < e->pl.n; i++)
            if (strcmp(e->pl.p[i].label, label) == 0) {
                if (e->pl.p[i].shown[0] && strcmp(e->pl.p[i].shown, a != NULL ? acx(a)->name : label) != 0)
                    send_change(e, NULL, NULL, e->pl.p[i].shown);
                else if (e->pl.p[i].shown[0])
                    copy_str(shown_as, sizeof shown_as, e->pl.p[i].shown);
                drop_at(e, i, 0);
                break;
            }
        if (e->pl.n == e->pl.cap) {
            size_t nc = e->pl.cap ? e->pl.cap * 2u : 64u;
            nas_plan *np = realloc(e->pl.p, nc * sizeof *np);
            if (np == NULL) {
                free(copy);
                return NULL;
            }
            e->pl.p = np;
            e->pl.cap = nc;
        }
        p = &e->pl.p[e->pl.n++];
        memset(p, 0, sizeof *p);
        p->subject = fp->subject;
        /* the computer id is the callsign's (CID records) */
        copy_str(p->ecid, sizeof p->ecid, nas_cid_of(e, label));
        /* the name it was shown under (the plan replaced had it) */
        if (shown_as[0])
            copy_str(p->shown, sizeof p->shown, shown_as);
    }
    free(p->msg);
    p->msg = copy;
    p->len = len;
    copy_str(p->label, sizeof p->label, label);
    p->at = nas_unix_s(e);
    p->from = fp->from;
    copy_slice(p->dep, sizeof p->dep, fp->plan.dep);
    copy_slice(p->dest, sizeof p->dest, fp->plan.dest);
    p->vfr = slice_eq_cstr(fp->plan.rules, "V");
    if (a != NULL)
        to_aircraft(e, p, a);
    show(e, p, 1);
    return a;
}

void nas_plan_bind(nas *e, v2c_aircraft *a)
{
    nas_plan *p = by_subject(e, a->session);
    v2_msg m;
    if (p == NULL) {
        /* asked for: the answer comes as any plan does */
        v2_msg_init(&m, V2_MSG_FLIGHT_PLAN_QUERY);
        m.u.fp_query.subject = a->session;
        (void)nas_send(e, &m);
        return;
    }
    to_aircraft(e, p, a);
    show(e, p, 1);
}

void nas_plan_unbind(nas *e, v2c_aircraft *a)
{
    nas_plan *p = by_subject(e, a->session);
    if (p == NULL)
        return;
    /* out of view: the plan may stay (the ARTCC's) or go from the client */
    e->pl.leaving = a->session;
    show(e, p, 1);
    e->pl.leaving = 0;
}

void nas_plan_refresh(nas *e, v2c_aircraft *a)
{
    nas_plan *p = a ? by_subject(e, a->session) : NULL;
    if (p != NULL && p->shown[0])
        show(e, p, 1);
}

void nas_push_plan(nas *e, v2c_aircraft *a) { nas_plan_refresh(e, a); }

void nas_plan_rescope(nas *e, const char *label)
{
    size_t i;
    for (i = 0; i < e->pl.n; i++)
        if (strcmp(e->pl.p[i].label, label) == 0)
            show(e, &e->pl.p[i], 0);
}

void nas_plan_refresh_label(nas *e, const char *label)
{
    size_t i;
    for (i = 0; i < e->pl.n; i++) {
        nas_plan *p = &e->pl.p[i];
        if (strcmp(p->label, label) == 0 && p->shown[0] &&
            plan_active(e, p, in_view(e, p->subject)) != (int)p->active)
            show(e, p, 1);
    }
}

int nas_plan_in_scope(nas *e, const nas_plan *p) { return in_scope(e, p, in_view(e, p->subject)); }

void nas_plan_set_cid(nas *e, nas_plan *p, const char *cid)
{
    v2c_aircraft *a;
    if (strcmp(p->ecid, cid) == 0)
        return;
    copy_str(p->ecid, sizeof p->ecid, cid);
    a = in_view(e, p->subject);
    if (p->shown[0])
        show(e, p, 1);
    if (a != NULL && acx(a)->fp != NULL) {
        memcpy(acx(a)->ecid, p->ecid, sizeof p->ecid);
        nas_plan_views(e, a); /* ERAM blocks, strips */
    }
}

int nas_plan_network_vfr(const nas_plan *p) { return network_vfr(p); }

const char *nas_plan_cid(nas *e, const char *callsign)
{
    const nas_plan *p = nas_plan_by_label(e, callsign);
    return p != NULL ? p->ecid : NULL;
}

void nas_push_flight_plans(nas *e, nas_conn *c, const nas_topic *t)
{
    size_t i, n = 0;
    buf *b;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner)
        return;
    for (i = 0; i < e->pl.n; i++) {
        nas_plan *p = &e->pl.p[i];
        v2c_aircraft *a = in_view(e, p->subject);
        if (in_scope(e, p, a)) {
            copy_str(p->shown, sizeof p->shown, a != NULL ? acx(a)->name : p->label);
            n++;
        } else {
            p->shown[0] = '\0';
        }
    }
    b = nas_call(c, "ReceiveFlightPlans", 2);
    nas_topic_put(b, t);
    mp_array(b, (uint32_t)n);
    for (i = 0; i < e->pl.n; i++)
        if (e->pl.p[i].shown[0])
            put_plan(e, &e->pl.p[i], in_view(e, e->pl.p[i].subject), b);
    nas_call_send(c);
}

void nas_plan_reset(nas *e)
{
    size_t i;
    for (i = 0; i < e->pl.n; i++)
        free(e->pl.p[i].msg);
    free(e->pl.p);
    memset(&e->pl, 0, sizeof e->pl);
}
