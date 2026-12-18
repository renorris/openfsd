/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: flight strips and departure clearances (TDLS) for the ARTCCs
 * run here (docs/v2-server.md#facility-automation).
 *
 * Strips, for every ATCT with a strips adaptation, each pass:
 *   - a departure strip prints (a STRIP record in the facility's printer)
 *     when a plan departing its airport, or an underlying facility's, is
 *     first filed, and again for every amendment of what the strip shows,
 *     with a revision number from 1 (the outdated ones leave the printer;
 *     strips placed in bays stay); never once the flight is airborne;
 *   - an arrival strip prints, once, when an airborne flight to its airport
 *     is under NAS_STRIP_ARR_MIN minutes out (facilities that print them);
 *   - what printed is kept per plan (a STRIP_PLAN record), so the automation
 *     moving to another edge, or a pilot reconnecting, prints nothing twice;
 *   - NAS_STRIP_CLOSE_MS after the last controller of the facility left, it
 *     closes: every strip but separators goes;
 *   - a strip pushed to a facility nobody works is deleted.
 * TDLS, for every facility of the ARTCC with a TDLS adaptation (a TDLS
 * record per flight, in the ARTCC):
 *   - a plan departing its airport is on the DCL list from its filing (an
 *     aircraft not connected too);
 *   - a clearance sent (the CLEARANCE record a controller's client writes)
 *     moves it to the PDC list, its clearance and text kept;
 *   - dumped, departed or two hours on a list: it is done for good;
 *   - a pilot that comes back (or comes, for a plan kept while it was away)
 *     before departing gets its PDC again, as a message from the server, and
 *     its plan its clearance record.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "atc/fields.h"
#include "atc/kinds.h"
#include "atc/strips.h"
#include "core/log.h"
#include "v2srv/auto.h"

#define GONE_MS 300000u        /* a plan's strip memory outlives it this long */

static int is_atct(const nas_fac *f)
{
    return f->type == NAS_FAC_ATCT || f->type == NAS_FAC_ATCT_TRACON || f->type == NAS_FAC_ATCT_RAPCON;
}

static int is_sep(int type) { return type >= NAS_STRIP_HANDWRITTEN_SEP && type <= NAS_STRIP_GREEN_SEP; }

/* Is the airport apt facility f's (its id, or K and its id)? */
static int airport_of(const v2s_fmodel *md, const char *fac, const char *apt)
{
    size_t n = strlen(fac);
    if (apt == NULL || apt[0] == '\0')
        return 0;
    if (strcmp(fac, apt) == 0 || au_same_airport(md, fac, apt))
        return 1;
    return n == 3 && strlen(apt) == 4 && apt[0] == 'K' && strcmp(apt + 1, fac) == 0;
}

/* Does a plan depart facility fi's airport or an underlying facility's? */
static int departs(const v2s_fmodel *md, const nas_artcc *a, int fi, const char *dep)
{
    size_t k;
    int p;
    if (airport_of(md, a->fac[fi].id, dep))
        return 1;
    for (k = 0; k < a->nfac; k++)
        for (p = a->fac[k].parent; p >= 0; p = a->fac[p].parent)
            if (p == fi && airport_of(md, a->fac[k].id, dep))
                return 1;
    return 0;
}

/* Who works facility fi now (a controller whose position is the facility's). */
static int staffed(v2s_auto *u, const nas_artcc *a, int fi)
{
    size_t i;
    for (i = 0; i < u->nctl; i++) {
        const au_ctl *c = &u->ctl[i];
        const nas_pos *p;
        if (!c->controls)
            continue;
        p = au_pos_of(u, a, c->id, 0, c->callsign);
        if (p != NULL && p->fac == fi)
            return 1;
    }
    return 0;
}

static au_stripfac *stf_of(v2s_auto *u, const char *fac)
{
    size_t i;
    for (i = 0; i < u->nstf; i++)
        if (strcmp(u->stf[i].fac, fac) == 0)
            return &u->stf[i];
    if (au_grow((void **)&u->stf, &u->capstf, u->nstf, sizeof *u->stf) != 0)
        return NULL;
    memset(&u->stf[u->nstf], 0, sizeof u->stf[0]);
    au_cpy(u->stf[u->nstf].fac, sizeof u->stf[0].fac, fac);
    u->stf[u->nstf].left_ms = u->now ? u->now : 1u; /* not seen staffed yet: as if just left */
    return &u->stf[u->nstf++];
}

/* ---- strip items -------------------------------------------------------------------------------- */

typedef struct {
    char id[NAS_STRIP_ID_MAX + 1];
    nas_strip_item it;
    nas_strip_loc l;
} strip_rec;

/* The facility's strip records (caller frees). */
static strip_rec *strips_of(v2s_auto *u, const char *fac, size_t *n)
{
    v2s_frec_view r;
    strip_rec *v = NULL;
    size_t i, cap = 0;
    *n = 0;
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++) {
        if (r.kind != NAS_FK_STRIP || strcmp(r.facility, fac) != 0)
            continue;
        if (au_grow((void **)&v, &cap, *n, sizeof *v) != 0)
            break;
        au_cpy(v[*n].id, sizeof v[*n].id, r.key);
        if (nas_read_strip_rec(r.value, r.key, &v[*n].it, &v[*n].l) == 0)
            (*n)++;
    }
    return v;
}

/* The computer id the ARTCC gave a callsign ("" none). */
static void cid_of(v2srv *v, const char *artcc, const char *label, char out[4])
{
    int d;
    out[0] = '\0';
    for (d = 0; d < 10 && out[0] == '\0'; d++) {
        char key[5];
        slice s;
        nas_cidrec *r = malloc(sizeof *r);
        size_t i;
        if (r == NULL)
            return;
        nas_cid_key(d, key);
        if (au_rec_get(v, artcc, NAS_FK_CID, key, &s) && nas_read_cidrec(s, r) == 0)
            for (i = 0; i < r->n; i++)
                if (strcmp(r->e[i].callsign, label) == 0 && (out[0] == '\0' || strcmp(r->e[i].cid, out) < 0))
                    au_cpy(out, 4, r->e[i].cid);
        free(r);
    }
}

/* The code a flight's strip shows: its track's, else its plan's. */
static int code_of(v2s_auto *u, const nas_artcc *a, const au_plan *p, uint16_t *code)
{
    const au_tgt *t = au_tgt_by_label(u, p->label);
    nas_plancoderec pc;
    slice s;
    if (t != NULL && t->id == p->subject && t->tracked && t->k.beacon <= 07777u) {
        *code = t->k.beacon;
        return 1;
    }
    if (au_rec_get(u->v, a->id, NAS_FK_PLAN_CODE, p->label, &s) && nas_read_plancoderec(s, &pc) == 0 &&
        pc.code <= 07777u) {
        *code = pc.code;
        return 1;
    }
    return 0;
}

static int print(v2s_auto *u, const nas_artcc *a, const nas_fac *f, const au_plan *p, int type, int rev)
{
    strip_rec *v;
    nas_strip_item it;
    nas_strip_plan sp;
    nas_strip_loc l;
    nas_equip q;
    char typ[40], cid[4], key[NAS_STRIP_ID_MAX + 1], rv[8];
    double top = 0.0;
    size_t n, i;
    int any = 0, rc;
    buf b;
    memset(&sp, 0, sizeof sp);
    memset(&it, 0, sizeof it);
    memset(&l, 0, sizeof l);
    nas_equip_parse(p->aircraft, &q);
    nas_cat(typ, sizeof typ, q.type, q.faa_suffix[0] ? "/" : "", q.faa_suffix, (const char *)NULL);
    cid_of(u->v, a->id, p->label, cid);
    sp.callsign = p->label;
    sp.cid = cid;
    sp.equipment = typ;
    sp.has_beacon = code_of(u, a, p, &sp.beacon);
    sp.etd = 0;
    for (i = 0; p->etd[i] >= '0' && p->etd[i] <= '9' && i < 4; i++)
        sp.etd = sp.etd * 10 + (p->etd[i] - '0');
    sp.altitude = p->alt;
    sp.dep = p->dep;
    sp.dest = p->dest;
    sp.route = p->route ? p->route : "";
    sp.remarks = p->remarks ? p->remarks : "";
    nas_strip_fields(type, &sp, &it);
    if (type == NAS_STRIP_DEPARTURE && rev > 0)
        (void)nas_dec(it.field[1], sizeof it.field[1], rev, 0);
    au_cpy(it.aircraft_id, sizeof it.aircraft_id, p->label);
    it.type = type;
    /* one id per strip: the same at every edge that might print it */
    (void)nas_dec(rv, sizeof rv, rev, 0);
    nas_cat(key, sizeof key, p->label, type == NAS_STRIP_ARRIVAL ? "-A" : "-D", type == NAS_STRIP_ARRIVAL ? "" : rv,
            (const char *)NULL);
    au_cpy(it.id, sizeof it.id, key);
    /* last in the printer; the outdated departure strips leave it */
    v = strips_of(u, f->id, &n);
    for (i = 0; i < n; i++)
        if (v[i].l.where == NAS_STRIP_IN_PRINTER && (!any || v[i].l.order > top)) {
            top = v[i].l.order;
            any = 1;
        }
    l.where = NAS_STRIP_IN_PRINTER;
    l.order = any ? top + 1.0 : 0.0;
    l.how = NAS_STRIP_PRINTED;
    buf_init(&b, V2_FACDATA_VALUE_MAX + 64u);
    nas_put_strip_rec(&b, &it, &l);
    rc = b.len > V2_FACDATA_VALUE_MAX ? -1 : au_put_rec(u, f->id, NAS_FK_STRIP, key, 0, &b);
    buf_free(&b);
    if (rc == 0 && type == NAS_STRIP_DEPARTURE)
        for (i = 0; i < n; i++)
            if (v[i].l.where == NAS_STRIP_IN_PRINTER && v[i].it.type == NAS_STRIP_DEPARTURE &&
                strcmp(v[i].it.aircraft_id, p->label) == 0 && strcmp(v[i].id, key) != 0)
                au_del_rec(u, f->id, NAS_FK_STRIP, v[i].id);
    free(v);
    if (rc == 0)
        log_info("v2 automation: %s: %s strip printed for %s%s%s", f->id,
                 type == NAS_STRIP_ARRIVAL ? "arrival" : "departure", p->label, rev > 0 ? " revision " : "",
                 rev > 0 ? rv : "");
    return rc;
}

static int stripplan_get(v2srv *v, const char *fac, const char *label, nas_stripplanrec *out)
{
    slice s;
    return au_rec_get(v, fac, NAS_FK_STRIP_PLAN, label, &s) && nas_read_stripplanrec(s, out) == 0;
}

static void stripplan_put(v2s_auto *u, const char *fac, const char *label, const nas_stripplanrec *r)
{
    buf b;
    buf_init(&b, 128);
    nas_put_stripplanrec(&b, r);
    (void)au_put_rec(u, fac, NAS_FK_STRIP_PLAN, label, 0, &b);
    buf_free(&b);
}

/* Minutes to the destination at the present ground speed (-1 unknown). */
static double eta_min(const v2s_fmodel *md, const au_tgt *t, const char *dest)
{
    const nas_airport *ap = dest[0] ? nas_navdata_airport(&md->nav, dest) : NULL;
    if (ap == NULL || !ap->has_loc || t->t.gs_kt < 30.0)
        return -1.0;
    return nas_geo_nm(t->t.lat, t->t.lon, ap->loc.lat, ap->loc.lon) / t->t.gs_kt * 60.0;
}

static void print_pass(v2s_auto *u, const nas_artcc *a, int fi)
{
    const v2s_fmodel *md = au_model(u->v);
    const nas_fac *f = &a->fac[fi];
    size_t i;
    for (i = 0; i < u->npl && u->budget > 0; i++) {
        const au_plan *p = &u->pl[i];
        const au_tgt *t = au_tgt_by_label(u, p->label);
        nas_strip_flight fl;
        nas_stripplanrec sr;
        int have, due;
        if (t != NULL && t->id != p->subject)
            t = NULL; /* someone else with the callsign */
        memset(&fl, 0, sizeof fl);
        fl.atct = is_atct(f);
        fl.arrivals = f->strips_arrivals;
        fl.departs_here = departs(md, a, fi, p->dep);
        fl.arrives_here = airport_of(md, f->id, p->dest);
        if (!fl.departs_here && !fl.arrives_here)
            continue;
        fl.airborne = t != NULL && (!t->ground || au_plan_activated(u, a->id, t, p));
        fl.eta_min = t != NULL && !t->ground ? eta_min(md, t, p->dest) : -1.0;
        have = stripplan_get(u->v, f->id, p->label, &sr);
        if (!have)
            memset(&sr, 0, sizeof sr);
        /* the plan's revision: its first filing 0, then one more for each
         * amendment seen (kept when the facility reopens) */
        fl.dep_rev = sr.dep_printed ? (long)sr.rev : -1;
        fl.plan_rev = !have ? 0 : memcmp(sr.digest, p->digest, sizeof sr.digest) != 0 ? (long)sr.rev + 1 : (long)sr.rev;
        fl.arr_printed = sr.arr_printed;
        due = nas_strip_print_due(&fl);
        if (due == NAS_STRIP_PRINT_NONE)
            continue;
        if (due == NAS_STRIP_PRINT_DEP) {
            int rev = (int)fl.plan_rev;
            int arr_type = f->strips_arrivals && fl.arrives_here && !airport_of(md, f->id, p->dep);
            if (print(u, a, f, p, arr_type ? NAS_STRIP_ARRIVAL : NAS_STRIP_DEPARTURE, rev) != 0)
                continue;
            sr.dep_printed = 1;
            sr.rev = (uint16_t)rev;
            memcpy(sr.digest, p->digest, sizeof sr.digest);
        } else {
            if (print(u, a, f, p, NAS_STRIP_ARRIVAL, 0) != 0)
                continue;
            sr.arr_printed = 1;
            if (!have)
                memcpy(sr.digest, p->digest, sizeof sr.digest);
        }
        sr.at_ms = u->now ? u->now : 1u;
        stripplan_put(u, f->id, p->label, &sr);
    }
}

/* What printed of plans that are gone goes GONE_MS after (the same hold as
 * computer ids: a pilot back meanwhile prints nothing twice). */
static void plan_memory(v2s_auto *u, const char *fac)
{
    keys ks, gone;
    size_t i, k;
    au_keys_of(u, fac, NAS_FK_STRIP_PLAN, &ks);
    memset(&gone, 0, sizeof gone);
    for (i = 0; i < ks.n; i++) {
        au_cidhold *h = NULL;
        if (au_plan_by_label(u, ks.k[i]) != NULL) {
            for (k = 0; k < u->nsg; k++)
                if (strcmp(u->sg[k].label, ks.k[i]) == 0 && strcmp(u->sg[k].artcc, fac) == 0)
                    u->sg[k] = u->sg[--u->nsg];
            continue;
        }
        for (k = 0; k < u->nsg && h == NULL; k++)
            if (strcmp(u->sg[k].label, ks.k[i]) == 0 && strcmp(u->sg[k].artcc, fac) == 0)
                h = &u->sg[k];
        if (h == NULL) {
            if (au_grow((void **)&u->sg, &u->capsg, u->nsg, sizeof *u->sg) != 0)
                continue;
            h = &u->sg[u->nsg++];
            memset(h, 0, sizeof *h);
            au_cpy(h->artcc, sizeof h->artcc, fac);
            au_cpy(h->label, sizeof h->label, ks.k[i]);
            h->since_ms = u->now;
        }
        if ((uint32_t)(u->now - h->since_ms) >= GONE_MS) {
            au_keys_add(&gone, ks.k[i]);
            *h = u->sg[--u->nsg];
        }
    }
    au_keys_del(u, fac, NAS_FK_STRIP_PLAN, &gone);
    free(ks.k);
}

/* A closed facility opens again: what it printed is printed again (the
 * departure strips of flights still on the ground, the arrival strips
 * due), under the revisions they had. */
static void reopen(v2s_auto *u, const char *fac)
{
    keys ks;
    size_t i;
    au_keys_of(u, fac, NAS_FK_STRIP_PLAN, &ks);
    for (i = 0; i < ks.n; i++) {
        nas_stripplanrec sr;
        if (stripplan_get(u->v, fac, ks.k[i], &sr) && (sr.dep_printed || sr.arr_printed)) {
            sr.dep_printed = 0;
            sr.arr_printed = 0;
            stripplan_put(u, fac, ks.k[i], &sr);
        }
    }
    free(ks.k);
}

/* Staffing: closed NAS_STRIP_CLOSE_MS after the last controller left; a
 * strip pushed while nobody works it goes. Strips pushed while it was
 * worked are delivered (kept). 1: the facility is open (strips print). */
static int staffing_pass(v2s_auto *u, const nas_artcc *a, int fi)
{
    const nas_fac *f = &a->fac[fi];
    au_stripfac *sf = stf_of(u, f->id);
    strip_rec *v;
    keys gone;
    size_t n, i;
    int on = staffed(u, a, fi);
    if (sf == NULL)
        return 0;
    if (on) {
        if (sf->closed) {
            log_info("v2 automation: %s: open again: its strips print again", f->id);
            reopen(u, f->id);
        }
        sf->staffed = 1;
        sf->closed = 0;
    } else if (sf->staffed) {
        sf->staffed = 0;
        sf->left_ms = u->now ? u->now : 1u;
    }
    v = strips_of(u, f->id, &n);
    memset(&gone, 0, sizeof gone);
    for (i = 0; i < n; i++) {
        if (v[i].l.how != NAS_STRIP_PLACED)
            continue;
        if (!on) {
            au_keys_add(&gone, v[i].id); /* pushed to a facility nobody works */
        } else if (u->budget > 0) {
            buf b;
            v[i].l.how = NAS_STRIP_KEPT; /* delivered */
            buf_init(&b, V2_FACDATA_VALUE_MAX + 64u);
            nas_put_strip_rec(&b, &v[i].it, &v[i].l);
            (void)au_put_rec(u, f->id, NAS_FK_STRIP, v[i].id, 0, &b);
            buf_free(&b);
        }
    }
    if (!on && !sf->closed && nas_strip_closed(sf->left_ms, u->now)) {
        for (i = 0; i < n; i++)
            if (!is_sep(v[i].it.type) && v[i].l.how != NAS_STRIP_PLACED)
                au_keys_add(&gone, v[i].id);
        if (gone.n <= (size_t)(u->budget > 0 ? u->budget : 0)) {
            sf->closed = 1;
            log_info("v2 automation: %s: closed (nobody for %u minutes): its strips are cleared", f->id,
                     (unsigned)(NAS_STRIP_CLOSE_MS / 60000u));
        }
    }
    au_keys_del(u, f->id, NAS_FK_STRIP, &gone);
    free(gone.k);
    free(v);
    return !sf->closed;
}

/* ---- TDLS ----------------------------------------------------------------------------------------- */

static int tdls_get(v2srv *v, const char *artcc, const char *label, nas_tdlsrec *out)
{
    slice s;
    return au_rec_get(v, artcc, NAS_FK_TDLS, label, &s) && nas_read_tdlsrec(s, out) == 0;
}

static int tdls_put(v2s_auto *u, const char *artcc, const char *label, const nas_tdlsrec *r)
{
    buf b;
    int rc;
    buf_init(&b, 4096);
    nas_put_tdlsrec(&b, r);
    rc = b.len > V2_FACDATA_VALUE_MAX ? -1 : au_put_rec(u, artcc, NAS_FK_TDLS, label, 0, &b);
    buf_free(&b);
    return rc;
}

/* Does a plan depart an airport of one of the ARTCC's TDLS facilities? */
static int tdls_departs(const v2s_fmodel *md, const nas_artcc *a, const char *dep)
{
    size_t k;
    for (k = 0; k < a->nfac; k++)
        if (a->fac[k].has_tdls && airport_of(md, a->fac[k].id, dep))
            return 1;
    return 0;
}

/* The SID and transition the route's first point selects in each TDLS list
 * of the facility the flight departs (the base list and every operational
 * configuration, with the facility's default): what the clearance starts
 * from. */
static void tdls_picks(const v2s_fmodel *md, const nas_artcc *a, const au_plan *p, nas_tdlsrec *r)
{
    size_t k;
    int o;
    r->npick = 0;
    memset(r->pick, 0, sizeof r->pick);
    for (k = 0; k < a->nfac; k++)
        if (a->fac[k].has_tdls && a->fac[k].ntdls > 0 && airport_of(md, a->fac[k].id, p->dep))
            break;
    if (k == a->nfac)
        return;
    for (o = -1; o < a->fac[k].tdls_nopc && r->npick < NAS_TDLS_PICKS; o++) {
        const nas_tdls_tr *t = nas_tdls_select(a, (int)k, o, p->route ? p->route : "");
        size_t i;
        if (t == NULL)
            continue;
        for (i = 0; i < r->npick && strcmp(r->pick[i].opc_id, t->opc_id) != 0; i++)
            ;
        if (i < r->npick)
            continue;
        au_cpy(r->pick[r->npick].opc_id, sizeof r->pick[r->npick].opc_id, t->opc_id);
        au_cpy(r->pick[r->npick].sid, sizeof r->pick[r->npick].sid, t->sid);
        au_cpy(r->pick[r->npick].trans, sizeof r->pick[r->npick].trans, t->trans);
        r->npick++;
    }
}

/* The PDC text: what the pilot read. */
static void pdc_text(v2s_auto *u, const nas_artcc *a, const au_plan *p, const uint8_t *clr, size_t n, char *out,
                     size_t cap)
{
    nas_clearance c;
    mp_reader r;
    slice raw;
    uint16_t code = 0;
    int has = code_of(u, a, p, &code);
    mp_reader_init(&r, clr, n);
    if (nas_read_clearance(&r, &c, &raw) != 0)
        memset(&c, 0, sizeof c);
    nas_pdc_text(out, cap, p->label, p->dep, p->dest, p->route ? p->route : "", has, code, &c);
}

static void tdls_pass(v2s_auto *u, const nas_artcc *a)
{
    const v2s_fmodel *md = au_model(u->v);
    keys ks, gone;
    size_t i;
    /* on the DCL list from filing; any flight a controller sent a clearance
     * (its PDC is delivered and kept whatever the airport) */
    for (i = 0; i < u->npl && u->budget > 0; i++) {
        const au_plan *p = &u->pl[i];
        nas_tdlsrec r;
        char key[17];
        uint64_t w;
        slice cl;
        if (tdls_get(u->v, a->id, p->label, &r))
            continue;
        nas_hex64(key, p->subject);
        if ((au_network_vfr(p) || !tdls_departs(md, a, p->dep)) &&
            !(v2s_facdata_peek(u->v, a->id, NAS_FK_CLEARANCE, key, &w, &cl) == 0 && cl.n > 1))
            continue;
        memset(&r, 0, sizeof r);
        r.state = NAS_TDLS_DCL;
        r.since_ms = u->now ? u->now : 1u;
        r.subject = p->subject;
        tdls_picks(md, a, p, &r);
        (void)tdls_put(u, a->id, p->label, &r);
    }
    au_keys_of(u, a->id, NAS_FK_TDLS, &ks);
    memset(&gone, 0, sizeof gone);
    for (i = 0; i < ks.n && u->budget > 0; i++) {
        const au_plan *p = au_plan_by_label(u, ks.k[i]);
        const au_tgt *t = p ? au_tgt_by_label(u, p->label) : NULL;
        nas_tdlsrec r, was;
        char key[17];
        slice cl;
        uint64_t w;
        int have_cl;
        if (!tdls_get(u->v, a->id, ks.k[i], &r))
            continue;
        was = r;
        if (t != NULL && t->id != p->subject)
            t = NULL;
        if (p == NULL) {
            /* the plan is gone (its pilot away): the record waits out its two hours */
            if ((uint32_t)(u->now - r.since_ms) >= NAS_TDLS_LIST_MS)
                au_keys_add(&gone, ks.k[i]);
            continue;
        }
        nas_hex64(key, p->subject);
        have_cl = v2s_facdata_peek(u->v, a->id, NAS_FK_CLEARANCE, key, &w, &cl) == 0 && cl.n >= 1;
        if (have_cl && cl.p[0] != 0 && !r.dumped) {
            r.dumped = 1; /* dumped: final */
            r.state = NAS_TDLS_DONE;
        }
        /* A plan can attach before the next pass. Its clearance was
         * then copied under the pilot's id by the server (writer 0).
         * Once sent, a copy on reconnect is not a new clearance. */
        if (have_cl && cl.n > 1 && cl.n - 1u <= sizeof r.clr && r.state != NAS_TDLS_DONE &&
            (r.state == NAS_TDLS_DCL || (w != 0 &&
             (r.nclr != cl.n - 1u || memcmp(r.clr, cl.p + 1, cl.n - 1u) != 0)))) {
            const au_ctl *c = au_ctl_of(u, w);
            /* a clearance sent: on the PDC list */
            if (r.state == NAS_TDLS_DCL)
                r.since_ms = u->now ? u->now : 1u;
            r.state = NAS_TDLS_PDC;
            r.sent_by = w;
            au_cpy(r.sent_by_label, sizeof r.sent_by_label, c ? c->callsign : "");
            r.nclr = cl.n - 1u;
            memcpy(r.clr, cl.p + 1, r.nclr);
            pdc_text(u, a, p, r.clr, r.nclr, r.text, sizeof r.text);
            /* delivered now to a pilot online; else when it comes */
            if (t != NULL) {
                if (v2s_server_text(u->v, p->subject, r.text) == 0)
                    log_info("v2 automation: %s: PDC sent to %s", a->id, p->label);
                r.subject = p->subject;
            } else {
                r.subject = 0; /* not delivered yet */
            }
        }
        if (r.state == NAS_TDLS_DCL)
            tdls_picks(md, a, p, &r); /* an amended route selects again */
        if (r.state != NAS_TDLS_DONE &&
            ((t != NULL && au_plan_activated(u, a->id, t, p)) ||
             (uint32_t)(u->now - r.since_ms) >= NAS_TDLS_LIST_MS))
            r.state = NAS_TDLS_DONE; /* departed, or two hours on its list */
        if (r.subject != p->subject && t != NULL) {
            /* its pilot is (back) online with the plan */
            if (r.state == NAS_TDLS_PDC && t->ground && !au_plan_activated(u, a->id, t, p)) {
                buf b;
                if (!have_cl) {
                    buf_init(&b, r.nclr + 1u);
                    buf_put(&b, &r.dumped, 1);
                    buf_put(&b, r.clr, r.nclr);
                    (void)au_put_rec(u, a->id, NAS_FK_CLEARANCE, key, p->subject, &b);
                    buf_free(&b);
                }
                if (r.text[0] && v2s_server_text(u->v, p->subject, r.text) == 0)
                    log_info("v2 automation: %s: the PDC for %s is sent again", a->id, p->label);
            }
            r.subject = p->subject;
        } else if (t == NULL && r.subject != p->subject && r.state != NAS_TDLS_PDC) {
            r.subject = p->subject; /* a plan kept for it, not connected */
        }
        if (memcmp(&r, &was, sizeof r) != 0)
            (void)tdls_put(u, a->id, ks.k[i], &r);
    }
    au_keys_del(u, a->id, NAS_FK_TDLS, &gone);
    free(ks.k);
}

void v2s_auto_plan_attached(v2srv *v, uint64_t kept, uint64_t session)
{
    v2s_frec_view r;
    size_t i, n = 0;
    struct {
        char fac[V2S_FACID_MAX + 1];
        uint8_t kind;
        uint8_t *val;
        size_t len;
    } mv[16];
    char key[17];
    if (kept == 0 || session == 0)
        return;
    /* the clearance and hold annotations of the plan are the pilot's now */
    for (i = 0; v2s_facdata_at(v, i, &r) == 0 && n < 16; i++)
        if (r.subject == kept && (r.kind == NAS_FK_CLEARANCE || r.kind == NAS_FK_HOLD) &&
            (mv[n].val = malloc(r.value.n ? r.value.n : 1u)) != NULL) {
            au_cpy(mv[n].fac, sizeof mv[n].fac, r.facility);
            mv[n].kind = r.kind;
            mv[n].len = r.value.n;
            if (r.value.n)
                memcpy(mv[n].val, r.value.p, r.value.n);
            n++;
        }
    nas_hex64(key, session);
    for (i = 0; i < n; i++) {
        (void)v2s_facdata_server_put_s(v, mv[i].fac, mv[i].kind, key, session,
                                       slice_make((const char *)mv[i].val, mv[i].len));
        free(mv[i].val);
    }
}

/* ---- the ARTCC's pass ------------------------------------------------------------------------------- */

void au_strips_run(v2s_auto *u, const nas_artcc *a)
{
    size_t fi;
    for (fi = 0; fi < a->nfac; fi++) {
        const nas_fac *f = &a->fac[fi];
        if (!f->has_strips)
            continue;
        if (staffing_pass(u, a, (int)fi))
            print_pass(u, a, (int)fi); /* a closed facility prints nothing */
        plan_memory(u, f->id);
    }
    tdls_pass(u, a);
}
