/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* Flight strips: each facility with a strips adaptation has a printer and
 * bays of racks (facility data). Strip items (flight strips, blank strips,
 * separators) are facility records (frec.c), so every controller of the
 * facility sees the same printer and bays; an item's record says where it
 * is (the printer, or a bay and rack, ordered by a number) and how it got
 * there, which tells the client to show a new item.
 *
 * A flight strip is printed on request, and when another controller pushes
 * an aircraft to this position (v2 ATC_DATA STRIP or PUSH_DEP, FSD #PC ST
 * and DP) and the facility has no strip for it yet. Moving an item to a
 * bay of another facility moves its record there and tells that facility's
 * controllers with ATC_DATA STRIP, as an FSD client would; with nobody
 * staffing it the strip is deleted and the result says so.
 */
#include "nas/internal.h"

#include <stdlib.h>
#include <string.h>

#include "atc/strips.h"

#define CAT "FlightStrips"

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

static void slice_str(char *out, size_t cap, slice s)
{
    size_t n = s.n < cap - 1u ? s.n : cap - 1u;
    if (n)
        memcpy(out, s.p, n);
    out[n] = '\0';
}

/* A facility with a strips adaptation: its index, or -1. */
static int strips_fac(nas *e, const char *id)
{
    const nas_artcc *a = art(e);
    int fi = a != NULL && id != NULL ? nas_artcc_facility(a, id) : -1;
    return fi >= 0 && a->fac[fi].has_strips ? fi : -1;
}

static int rec_of(const nas_frec *r, nas_strip_item *it, nas_strip_loc *l)
{
    return nas_read_strip_rec(slice_make((const char *)r->val, r->len), r->key, it, l);
}

/* The pilot is gone (not in view). */
static void mark_disconnected(nas *e, nas_strip_item *it)
{
    v2c_aircraft *a = it->aircraft_id[0] ? nas_find_name(e, it->aircraft_id) : NULL;
    it->disconnected = it->aircraft_id[0] != '\0' && !is_pilot(a);
}

/* Where an item shows: its bay and rack, or the printer (a bay this
 * facility does not have, too). */
static const nas_strip_bay *placed(nas *e, int fi, const nas_strip_loc *l, int *rack)
{
    const nas_strip_bay *b = l->where == NAS_STRIP_IN_BAY ? nas_artcc_bay(art(e), fi, l->bay) : NULL;
    if (b != NULL)
        *rack = l->rack < b->racks ? l->rack : b->racks - 1;
    return b;
}

/* ---- the state ------------------------------------------------------------------------- */

typedef struct {
    const char *id;
    double order;
} slot_item;

static int by_order(const void *x, const void *y)
{
    const slot_item *a = x, *b = y;
    if (a->order < b->order)
        return -1;
    if (a->order > b->order)
        return 1;
    return strcmp(a->id, b->id);
}

/* The items in the printer (bay NULL) or one rack, in order. *n items
 * (caller frees). */
static slot_item *collect(nas *e, int fi, const char *fac, const nas_strip_bay *bay, int rack, size_t *n)
{
    size_t i, k = 0, total = nas_frec_count(e);
    slot_item *v = malloc((total ? total : 1u) * sizeof *v);
    *n = 0;
    if (v == NULL)
        return NULL;
    for (i = 0; i < total; i++) {
        const nas_frec *r = nas_frec_at(e, i);
        nas_strip_item it;
        nas_strip_loc l;
        const nas_strip_bay *b;
        int rk = 0;
        if (r->kind != NAS_FK_STRIP || strcmp(r->fac, fac) != 0 || rec_of(r, &it, &l) != 0)
            continue;
        b = placed(e, fi, &l, &rk);
        if (b != bay || (bay != NULL && rk != rack))
            continue;
        v[k].id = r->key;
        v[k].order = l.order;
        k++;
    }
    qsort(v, k, sizeof *v, by_order);
    *n = k;
    return v;
}

typedef struct {
    int new_printer, new_arr_printer;
    const char *new_bay;           /* NULL none */
    const char *by;                /* the session that did it, NULL none */
} st_flags;

static void put_state(nas *e, buf *b, int fi, const char *fac, const st_flags *fl)
{
    const nas_artcc *a = art(e);
    slot_item *v;
    size_t n, i, j;
    uint32_t nb = 0;
    v = collect(e, fi, fac, NULL, 0, &n);
    mp_array(b, 6);
    mp_array(b, (uint32_t)n);
    for (i = 0; i < n; i++)
        mp_str(b, v[i].id);
    free(v);
    for (j = 0; j < a->nbay; j++)
        nb += a->bay[j].fac == fi;
    mp_array(b, nb);
    for (j = 0; j < a->nbay; j++) {
        const nas_strip_bay *bay = &a->bay[j];
        int rk;
        if (bay->fac != fi)
            continue;
        mp_array(b, 2);
        mp_str(b, bay->id);
        mp_array(b, (uint32_t)bay->racks);
        for (rk = 0; rk < bay->racks; rk++) {
            v = collect(e, fi, fac, bay, rk, &n);
            mp_array(b, (uint32_t)n);
            for (i = 0; i < n; i++)
                mp_str(b, v[i].id);
            free(v);
        }
    }
    mp_bool(b, fl->new_printer);
    mp_bool(b, fl->new_arr_printer);
    mp_str(b, fl->new_bay);
    mp_str(b, fl->by);
}

static void send_state(nas *e, nas_conn *c, const nas_topic *t, int fi, const st_flags *fl)
{
    buf *b = nas_call(c, "ReceiveFlightStripsState", 2);
    nas_topic_put(b, t);
    put_state(e, b, fi, t->facility, fl);
    nas_call_send(c);
}

/* Items to one subscription: every item of the facility, or one. */
static void send_items(nas *e, nas_conn *c, const nas_topic *t, const nas_frec *only)
{
    size_t i, total = nas_frec_count(e);
    uint32_t n = 0;
    buf *b;
    if (only == NULL) {
        for (i = 0; i < total; i++) {
            const nas_frec *r = nas_frec_at(e, i);
            nas_strip_item it;
            nas_strip_loc l;
            n += r->kind == NAS_FK_STRIP && strcmp(r->fac, t->facility) == 0 && rec_of(r, &it, &l) == 0;
        }
    } else {
        n = 1;
    }
    b = nas_call(c, "ReceiveStripItems", 2);
    nas_topic_put(b, t);
    mp_array(b, n);
    for (i = 0; n > 0 && i < (only ? 1u : total); i++) {
        const nas_frec *r = only ? only : nas_frec_at(e, i);
        nas_strip_item it;
        nas_strip_loc l;
        if (r->kind != NAS_FK_STRIP || strcmp(r->fac, t->facility) != 0 || rec_of(r, &it, &l) != 0)
            continue;
        mark_disconnected(e, &it);
        nas_put_strip_item(b, &it);
        n--;
    }
    while (n > 0) { /* never: keep the count right */
        mp_nil(b);
        n--;
    }
    nas_call_send(c);
}

void nas_strips_push(nas *e, nas_conn *c, const nas_topic *t)
{
    static const st_flags none = {0, 0, NULL, NULL};
    int fi;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner || (fi = strips_fac(e, t->facility)) < 0)
        return;
    nas_frec_sync(e, 0);
    send_items(e, c, t, NULL);
    send_state(e, c, t, fi, &none);
}

void nas_strips_frec(nas *e, const nas_frec *r, int del)
{
    nas_conn *c = e->owner;
    nas_strip_item it;
    nas_strip_loc l;
    st_flags fl;
    char by[17];
    size_t i;
    int fi;
    if (r->kind != NAS_FK_STRIP || !nas_can_call(c) || e->state != NAS_S_ONLINE || (fi = strips_fac(e, r->fac)) < 0)
        return;
    memset(&fl, 0, sizeof fl);
    if (r->writer != 0) {
        nas_hex64(by, r->writer);
        fl.by = by;
    }
    if (!del && rec_of(r, &it, &l) == 0) {
        const nas_fac *f = &art(e)->fac[fi];
        int rk;
        if (l.how == NAS_STRIP_PRINTED && l.where == NAS_STRIP_IN_PRINTER) {
            if (it.type == NAS_STRIP_ARRIVAL && f->strips_sep_printers)
                fl.new_arr_printer = 1;
            else
                fl.new_printer = 1;
        } else if (l.how == NAS_STRIP_PLACED && placed(e, fi, &l, &rk) != NULL) {
            fl.new_bay = l.bay;
        }
    }
    for (i = 0; i < c->nsubs; i++) {
        if (strcmp(c->subs[i].category, CAT) != 0 || strcmp(c->subs[i].facility, r->fac) != 0)
            continue;
        if (!del)
            send_items(e, c, &c->subs[i], r);
        send_state(e, c, &c->subs[i], fi, &fl);
    }
}

/* Items naming a, again (it came or went: IsDisconnected). */
static void refresh_aircraft(nas *e, v2c_aircraft *a)
{
    nas_conn *c = e->owner;
    size_t i, j;
    if (!is_pilot(a) || !nas_can_call(c) || e->state != NAS_S_ONLINE || !nas_frec_count(e))
        return;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        nas_strip_item it;
        nas_strip_loc l;
        if (r->kind != NAS_FK_STRIP || rec_of(r, &it, &l) != 0 || strcmp(it.aircraft_id, acx(a)->name) != 0)
            continue;
        for (j = 0; j < c->nsubs; j++)
            if (strcmp(c->subs[j].category, CAT) == 0 && strcmp(c->subs[j].facility, r->fac) == 0)
                send_items(e, c, &c->subs[j], r);
    }
}

static void v_bind(nas *e, v2c_aircraft *a) { refresh_aircraft(e, a); }

/* Unbinding: not gone from the view yet, so it is told as gone here. */
static void v_unbind(nas *e, v2c_aircraft *a)
{
    nas_conn *c = e->owner;
    size_t i, j;
    if (!is_pilot(a) || !nas_can_call(c) || e->state != NAS_S_ONLINE)
        return;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        nas_strip_item it;
        nas_strip_loc l;
        if (r->kind != NAS_FK_STRIP || rec_of(r, &it, &l) != 0 || strcmp(it.aircraft_id, acx(a)->name) != 0)
            continue;
        it.disconnected = 1;
        for (j = 0; j < c->nsubs; j++) {
            buf *b;
            if (strcmp(c->subs[j].category, CAT) != 0 || strcmp(c->subs[j].facility, r->fac) != 0)
                continue;
            b = nas_call(c, "ReceiveStripItems", 2);
            nas_topic_put(b, &c->subs[j]);
            mp_array(b, 1);
            nas_put_strip_item(b, &it);
            nas_call_send(c);
        }
    }
}

const nas_view_hooks nas_strips_view = {v_bind, v_unbind, NULL, NULL, NULL, NULL, NULL, NULL};

/* ---- writing --------------------------------------------------------------------------- */

static int put_rec(nas *e, const char *fac, const nas_strip_item *it, const nas_strip_loc *l)
{
    buf b;
    int rc;
    buf_init(&b, V2_FACDATA_VALUE_MAX + 64u);
    nas_put_strip_rec(&b, it, l);
    rc = b.err || b.len > V2_FACDATA_VALUE_MAX ? -1 : nas_frec_put(e, fac, NAS_FK_STRIP, it->id, 0, b.p, b.len);
    buf_free(&b);
    return rc;
}

/* The order number for index idx of a printer or rack (moving id there). */
static double order_at(nas *e, int fi, const char *fac, const nas_strip_bay *bay, int rack, int idx, const char *id)
{
    size_t n, i, k = 0;
    slot_item *v = collect(e, fi, fac, bay, rack, &n);
    double o;
    if (v == NULL)
        return 0.0;
    for (i = 0; i < n; i++) /* without the item itself */
        if (id == NULL || strcmp(v[i].id, id) != 0)
            v[k++] = v[i];
    if (k == 0)
        o = 0.0;
    else if (idx < 0 || (size_t)idx >= k)
        o = v[k - 1].order + 1.0;
    else if (idx == 0)
        o = v[0].order - 1.0;
    else
        o = (v[idx - 1].order + v[idx].order) / 2.0;
    free(v);
    return o;
}

static void new_id(nas *e, char out[NAS_STRIP_ID_MAX + 1])
{
    char hex[17], seq[12];
    nas_hex64(hex, e->self);
    (void)nas_dec(seq, sizeof seq, (long long)++e->strip_seq, 0);
    nas_cat(out, NAS_STRIP_ID_MAX + 1, hex, "-", seq, (const char *)NULL);
}

/* An airport of facility fi: its id, or K and its id. */
static int is_airport_of(const char *fac, const char *apt)
{
    size_t n = strlen(fac);
    if (apt == NULL || apt[0] == '\0')
        return 0;
    if (strcmp(fac, apt) == 0)
        return 1;
    return n == 3 && strlen(apt) == 4 && apt[0] == 'K' && strcmp(apt + 1, fac) == 0;
}

/* A flight strip of a, printed into the printer of facility fi. */
static int print_strip(nas *e, int fi, v2c_aircraft *a)
{
    const nas_fac *f = &art(e)->fac[fi];
    nas_ac *x = acx(a);
    nas_strip_item it;
    nas_strip_plan p;
    nas_strip_loc l;
    nas_equip q;
    v2_msg m;
    char equip[65], dep[9], dest[9], alt[17], route[512], rmk[512], typ[40];
    int type = NAS_STRIP_DEPARTURE;
    memset(&p, 0, sizeof p);
    memset(&it, 0, sizeof it);
    memset(&l, 0, sizeof l);
    equip[0] = dep[0] = dest[0] = alt[0] = route[0] = rmk[0] = '\0';
    if (x->fp != NULL && v2_msg_decode(slice_make((const char *)x->fp, x->fp_len), &m) == V2_MSG_OK) {
        slice_str(equip, sizeof equip, m.u.fp.plan.aircraft);
        slice_str(dep, sizeof dep, m.u.fp.plan.dep);
        slice_str(dest, sizeof dest, m.u.fp.plan.dest);
        slice_str(alt, sizeof alt, m.u.fp.plan.alt);
        slice_str(route, sizeof route, m.u.fp.plan.route);
        slice_str(rmk, sizeof rmk, m.u.fp.plan.remarks);
        p.etd = nas_int_of(m.u.fp.plan.dep_time);
    } else {
        copy_str(equip, sizeof equip, a->aircraft);
    }
    nas_equip_parse(equip, &q);
    nas_cat(typ, sizeof typ, q.type, q.faa_suffix[0] ? "/" : "", q.faa_suffix, (const char *)NULL);
    if (f->strips_arrivals && is_airport_of(f->id, dest) && !is_airport_of(f->id, dep))
        type = NAS_STRIP_ARRIVAL;
    p.callsign = x->name;
    p.cid = x->ecid;
    p.equipment = typ;
    if (x->have_track && x->trk.beacon <= 07777u) {
        p.has_beacon = 1;
        p.beacon = x->trk.beacon;
    }
    p.altitude = alt;
    p.dep = dep;
    p.dest = dest;
    p.route = route;
    p.remarks = rmk;
    new_id(e, it.id);
    copy_str(it.aircraft_id, sizeof it.aircraft_id, x->name);
    it.type = type;
    nas_strip_fields(type, &p, &it);
    l.where = NAS_STRIP_IN_PRINTER;
    l.order = order_at(e, fi, f->id, NULL, 0, -1, NULL);
    l.how = NAS_STRIP_PRINTED;
    return put_rec(e, f->id, &it, &l);
}

void nas_strips_pushed(nas *e, uint64_t target)
{
    const nas_artcc *a = art(e);
    v2c_aircraft *ac = e->c ? v2c_find_session(e->c, target) : NULL;
    size_t i;
    if (a == NULL || e->fac_i < 0 || !a->fac[e->fac_i].has_strips || !is_pilot(ac))
        return;
    /* one strip per aircraft: a push the records already carried is not printed twice */
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        nas_strip_item it;
        nas_strip_loc l;
        if (r->kind == NAS_FK_STRIP && strcmp(r->fac, a->fac[e->fac_i].id) == 0 && rec_of(r, &it, &l) == 0 &&
            strcmp(it.aircraft_id, acx(ac)->name) == 0)
            return;
    }
    (void)print_strip(e, e->fac_i, ac);
}

/* ---- commands ------------------------------------------------------------------------- */

typedef struct {
    nas *e;
    nas_conn *c;
    slice inv;
    const char *method;
    mp_reader *r;
    const char **reply;
} cmd;

static void done(cmd *k)
{
    if (k->reply != NULL)
        *k->reply = NULL;
    else
        nas_hub_complete_void(k->c->h, k->inv);
}

static void fail(cmd *k, const char *text)
{
    if (k->reply != NULL)
        *k->reply = text;
    else
        nas_fail(k->c, k->inv, k->method, text);
}

static int session_ok(cmd *k)
{
    if (k->e->owner != k->c || k->e->state != NAS_S_ONLINE) {
        fail(k, "No session is running.");
        return 0;
    }
    return 1;
}

static int writable(cmd *k)
{
    nas *e = k->e;
    if (!session_ok(k))
        return 0;
    if (!e->active || strcmp(e->role, "Observer") == 0) {
        fail(k, "Not allowed in the current state.");
        return 0;
    }
    return 1;
}

static int fac_arg(cmd *k, const char *id)
{
    int fi = strips_fac(k->e, id);
    if (fi < 0)
        fail(k, "Unknown facility.");
    return fi;
}

static void c_full(cmd *k)
{
    char fac[NAS_ID_MAX + 1];
    nas_topic t;
    size_t i;
    int fi;
    if (mp_read_cstr(k->r, fac, sizeof fac) != 0) {
        fail(k, "Malformed request.");
        return;
    }
    if (!session_ok(k) || (fi = fac_arg(k, fac)) < 0)
        return;
    done(k);
    if (!nas_can_call(k->c))
        return;
    nas_frec_sync(k->e, 0);
    /* to the subscription when there is one; else under the topic it names */
    for (i = 0; i < k->c->nsubs; i++)
        if (strcmp(k->c->subs[i].category, CAT) == 0 && strcmp(k->c->subs[i].facility, fac) == 0) {
            nas_strips_push(k->e, k->c, &k->c->subs[i]);
            return;
        }
    {
        static const st_flags none = {0, 0, NULL, NULL};
        buf tb;
        mp_reader tr;
        buf_init(&tb, sizeof t.raw);
        mp_array(&tb, 4);
        mp_str(&tb, CAT);
        mp_str(&tb, fac);
        mp_nil(&tb);
        mp_nil(&tb);
        mp_reader_init(&tr, tb.p, tb.len);
        if (!tb.err && nas_topic_read(&tr, &t) == 0) {
            send_items(k->e, k->c, &t, NULL);
            send_state(k->e, k->c, &t, fi, &none);
        }
        buf_free(&tb);
    }
}

static void c_request(cmd *k)
{
    char fac[NAS_ID_MAX + 1], acid[32];
    v2c_aircraft *a;
    int fi;
    if (mp_read_cstr(k->r, fac, sizeof fac) != 0 || mp_read_cstr(k->r, acid, sizeof acid) != 0) {
        fail(k, "Malformed request.");
        return;
    }
    if (!writable(k) || (fi = fac_arg(k, fac)) < 0)
        return;
    a = acid[0] ? nas_find_name(k->e, acid) : NULL;
    if (!is_pilot(a)) {
        fail(k, "Aircraft not found.");
        return;
    }
    if (print_strip(k->e, fi, a) != 0) {
        fail(k, "Too many strips.");
        return;
    }
    done(k);
}

static void c_blank(cmd *k)
{
    char fac[NAS_ID_MAX + 1];
    nas_strip_item it;
    nas_strip_loc l;
    int fi;
    if (mp_read_cstr(k->r, fac, sizeof fac) != 0) {
        fail(k, "Malformed request.");
        return;
    }
    if (!writable(k) || (fi = fac_arg(k, fac)) < 0)
        return;
    memset(&it, 0, sizeof it);
    memset(&l, 0, sizeof l);
    new_id(k->e, it.id);
    it.type = NAS_STRIP_BLANK;
    it.nfields = NAS_STRIP_BOXES;
    l.where = NAS_STRIP_IN_PRINTER;
    l.order = order_at(k->e, fi, fac, NULL, 0, -1, NULL);
    l.how = NAS_STRIP_PRINTED;
    if (put_rec(k->e, fac, &it, &l) != 0) {
        fail(k, "Too many strips.");
        return;
    }
    done(k);
}

/* Where a position puts an item at facility fi. -1: no such bay. */
static int locate(cmd *k, int fi, const nas_strip_pos *pos, const char *id, nas_strip_loc *l)
{
    const nas_strip_bay *bay = NULL;
    int rack = 0;
    memset(l, 0, sizeof *l);
    if (pos->bay[0]) {
        if ((bay = nas_artcc_bay(art(k->e), fi, pos->bay)) == NULL) {
            fail(k, "Unknown bay.");
            return -1;
        }
        rack = pos->rack >= 0 ? pos->rack : bay->default_rack >= 0 ? bay->default_rack : 0;
        if (rack >= bay->racks)
            rack = bay->racks - 1;
        l->where = NAS_STRIP_IN_BAY;
        copy_str(l->bay, sizeof l->bay, bay->id);
        l->rack = rack;
    }
    l->order = order_at(k->e, fi, art(k->e)->fac[fi].id, bay, rack, pos->index, id);
    return 0;
}

static void c_create(cmd *k)
{
    nas_strip_item it;
    nas_strip_pos pos;
    nas_strip_loc l;
    int fi;
    if (nas_read_strip_create(k->r, &it, &pos) != 0) {
        fail(k, "Malformed strip.");
        return;
    }
    if (!writable(k) || (fi = fac_arg(k, pos.facility)) < 0)
        return;
    if (it.id[0] == '\0' || nas_frec_get(k->e, pos.facility, NAS_FK_STRIP, it.id) != NULL)
        new_id(k->e, it.id);
    if (locate(k, fi, &pos, it.id, &l) != 0)
        return;
    l.how = l.where == NAS_STRIP_IN_BAY ? NAS_STRIP_PLACED : NAS_STRIP_PRINTED;
    if (put_rec(k->e, pos.facility, &it, &l) != 0) {
        fail(k, "Too many strips.");
        return;
    }
    done(k);
}

static void c_update(cmd *k)
{
    char fac[NAS_ID_MAX + 1];
    nas_strip_item it, old;
    nas_strip_loc l;
    const nas_frec *r;
    if (nas_read_strip_update(k->r, fac, sizeof fac, &it) != 0) {
        fail(k, "Malformed strip.");
        return;
    }
    if (!writable(k) || fac_arg(k, fac) < 0)
        return;
    if ((r = nas_frec_get(k->e, fac, NAS_FK_STRIP, it.id)) == NULL || rec_of(r, &old, &l) != 0) {
        fail(k, "No such strip.");
        return;
    }
    l.how = NAS_STRIP_KEPT;
    if (put_rec(k->e, fac, &it, &l) != 0) {
        fail(k, "Strip too large.");
        return;
    }
    done(k);
}

static void c_delete(cmd *k)
{
    char fac[NAS_ID_MAX + 1], id[NAS_STRIP_ID_MAX + 1];
    if (nas_read_strip_delete(k->r, fac, sizeof fac, id, sizeof id) != 0) {
        fail(k, "Malformed request.");
        return;
    }
    if (!writable(k) || fac_arg(k, fac) < 0)
        return;
    if (nas_frec_get(k->e, fac, NAS_FK_STRIP, id) != NULL)
        nas_frec_del(k->e, fac, NAS_FK_STRIP, id);
    done(k);
}

/* The controllers in view who work facility fi (not us). */
typedef struct {
    nas *e;
    int fi;
    uint64_t s[16];
    size_t n;
    int out_of_view;            /* worked by someone the client does not see */
} staff_ctx;

static void staff_one(void *ctx, v2c_aircraft *a)
{
    staff_ctx *w = ctx;
    const nas_pos *p;
    if (a->kind == V2_ROLE_PILOT || a->kind == V2_ROLE_OBSERVER || a->session == w->e->self || w->n >= 16)
        return;
    p = nas_pos_of(w->e, a->session, a->label, NULL);
    if (p != NULL && p->fac == w->fi)
        w->s[w->n++] = a->session;
}

static void result_move(cmd *k, int vacant)
{
    buf *b;
    if (k->reply != NULL) {
        *k->reply = vacant ? "Strip removed. The receiving facility is vacant." : NULL;
        return;
    }
    b = nas_hub_begin_result(k->c->h, k->inv);
    mp_str(b, vacant ? "PushedToVacantFacility" : "Succeeded");
    nas_hub_send(k->c->h);
}

static void c_move(cmd *k)
{
    char fac[NAS_ID_MAX + 1], id[NAS_STRIP_ID_MAX + 1];
    nas_strip_item it;
    nas_strip_pos pos;
    nas_strip_loc l, old;
    const nas_frec *r;
    int fi, to;
    if (nas_read_strip_move(k->r, fac, sizeof fac, id, sizeof id, &pos) != 0) {
        fail(k, "Malformed request.");
        return;
    }
    if (!writable(k) || (fi = fac_arg(k, fac)) < 0)
        return;
    if ((r = nas_frec_get(k->e, fac, NAS_FK_STRIP, id)) == NULL || rec_of(r, &it, &old) != 0) {
        fail(k, "No such strip.");
        return;
    }
    if (pos.facility[0] == '\0')
        copy_str(pos.facility, sizeof pos.facility, fac);
    if ((to = fac_arg(k, pos.facility)) < 0 || locate(k, to, &pos, id, &l) != 0)
        return;
    if (to == fi) {
        l.how = NAS_STRIP_KEPT;
        if (put_rec(k->e, fac, &it, &l) != 0) {
            fail(k, "Too many strips.");
            return;
        }
        result_move(k, 0);
        return;
    }
    /* to another facility: its record moves there when somebody works it;
     * else the strip is deleted (the client warns) */
    {
        staff_ctx w;
        v2c_aircraft *a = it.aircraft_id[0] ? nas_find_name(k->e, it.aircraft_id) : NULL;
        size_t i;
        memset(&w, 0, sizeof w);
        w.e = k->e;
        w.fi = to;
        if (k->e->c != NULL)
            v2c_each(k->e->c, staff_one, &w);
        /* the facility may be worked by a controller out of view: their
         * open positions say so (the server deletes a strip pushed to a
         * facility nobody works) */
        {
            const char *fid = art(k->e)->fac[to].id;
            size_t q;
            uint8_t j;
            for (q = 0; q < k->e->ps.n && w.n == 0 && !w.out_of_view; q++) {
                const nas_pr_ent *x = &k->e->ps.e[q];
                if (x->session == k->e->self || !x->r.active || x->r.role == NAS_ROLE_OBSERVER)
                    continue;
                for (j = 0; j < x->r.npos; j++)
                    if ((x->r.pos[j].primary || x->r.pos[j].active) && strcmp(x->r.pos[j].facility, fid) == 0)
                        w.out_of_view = 1;
            }
        }
        if (w.n > 0 || w.out_of_view) {
            l.how = NAS_STRIP_PLACED;
            if (put_rec(k->e, pos.facility, &it, &l) != 0) {
                fail(k, "Too many strips.");
                return;
            }
        }
        nas_frec_del(k->e, fac, NAS_FK_STRIP, id);
        for (i = 0; i < w.n && is_pilot(a); i++)
            (void)nas_send_atc_data_to(k->e, V2_ATC_STRIP, w.s[i], a->session, NULL);
        result_move(k, w.n == 0 && !w.out_of_view);
    }
}

typedef struct {
    const char *name;
    void (*fn)(cmd *k);
} cmd_row;

static const cmd_row CMDS[] = {
    {"RequestFullFlightStripsState", c_full}, {"RequestFlightStrip", c_request}, {"RequestBlankStrip", c_blank},
    {"CreateStripItem", c_create},           {"UpdateStripItem", c_update},     {"DeleteStripItem", c_delete},
    {"MoveStripItem", c_move},
};

void nas_strips_call(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r)
{
    cmd k;
    size_t i;
    memset(&k, 0, sizeof k);
    k.e = e;
    k.c = c;
    k.inv = inv;
    k.method = method;
    k.r = r;
    for (i = 0; i < sizeof CMDS / sizeof CMDS[0]; i++)
        if (strcmp(CMDS[i].name, method) == 0) {
            CMDS[i].fn(&k);
            return;
        }
    fail(&k, "Unknown strips command.");
}

const char *nas_browser_strip(nas *e, const char *op, mp_reader *r)
{
    cmd k;
    const char *answer = "Unknown action.";
    memset(&k, 0, sizeof k);
    k.e = e;
    k.c = e->owner;
    k.r = r;
    k.reply = &answer;
    if (strcmp(op, "print") == 0)
        c_request(&k);
    else if (strcmp(op, "blank") == 0)
        c_blank(&k);
    else if (strcmp(op, "new") == 0)
        c_create(&k);
    else if (strcmp(op, "edit") == 0)
        c_update(&k);
    else if (strcmp(op, "remove") == 0)
        c_delete(&k);
    else if (strcmp(op, "move") == 0)
        c_move(&k);
    return answer;
}
