/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The STARS automation: what a STARS facility's leader engine works out for
 * every display of the facility, published as facility records, and what
 * every engine shows from those records.
 *
 * The leader (ns_auto_leader: the lowest live controlling session whose
 * position shows the facility's STARS, the same at every engine) runs a
 * pass each second over the targets in its view:
 *   - conflict alerts: STARS_CA per pair, cleared after two clear passes;
 *   - ATPA: STARS_ATPA per trailing track (the track ahead of it in its
 *     approach volume, the in-trail minimum, the cone);
 *   - line numbers: STARS_LINE per flight, the lowest free of 1..99, given
 *     when the flight enters a list or is tracked in the facility, kept for
 *     5 minutes after it leaves all of them and never reused meanwhile;
 *   - automatic scratchpads: once per flight (the NAS_TRACK mark);
 *   - coasting tracks that are over (the phases ran out, or the target is
 *     back and tracked).
 * A track whose target leaves the network coasts: the engine of its owner
 * (the leader, for an owner with no engine) writes STARS_COAST, and the
 * owner's engine takes the target again when it comes back squawking the
 * assigned code with the same callsign. Every engine shows the records the
 * same way: coast phases from network time, cones, pairs, numbers.
 *
 * A new leader takes over the records as they are (a failover reassigns
 * nothing). A pass writes at most PASS_WRITES records: the rest waits for
 * the next one.
 */
#include "nas/starsint.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "nas/starsgeo.h"

#define PASS_US 1000000ull
#define COAST_LATE_MS 5000          /* a leaving target may still be in view this long elsewhere */
#define LOST_GRACE_US 3000000ull    /* a lost target's track waits this long for its coast record */
#define METAR_EVERY_US 300000000ull /* the system altimeter is asked for again */
#define PASS_WRITES 12
#define CA_CLEAR_PASSES 2
#define FT_PER_NM 6076.12
#define CMS_PER_KT 51.4444
#define PI 3.14159265358979323846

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

static double lat_deg(uint32_t v) { return (double)v * (360.0 / 4294967296.0) - 90.0; }
static double lon_deg(uint32_t v) { return (double)(int32_t)v * (360.0 / 4294967296.0); }

static uint32_t list_ms(nas *e) { return e->cfg.coast_list_ms > 0 ? (uint32_t)e->cfg.coast_list_ms : NAS_COAST_LIST_MS; }
static uint32_t keep_ms(nas *e) { return e->cfg.coast_keep_ms > 0 ? (uint32_t)e->cfg.coast_keep_ms : NAS_COAST_KEEP_MS; }
static uint32_t hold_ms(nas *e) { return e->cfg.line_hold_ms > 0 ? (uint32_t)e->cfg.line_hold_ms : NAS_LINE_HOLD_MS; }

static int has_sub(const nas_conn *c, const char *category)
{
    size_t i;
    for (i = 0; c != NULL && i < c->nsubs; i++)
        if (strcmp(c->subs[i].category, category) == 0)
            return 1;
    return 0;
}

/* The STARS facility the client displays (-1 none). */
static int shown_sf(nas *e)
{
    const nas_artcc *a = art(e);
    return a != NULL && e->pos != NULL ? nas_artcc_stars_facility(a, e->pos->fac) : -1;
}

/* ---- the leader -------------------------------------------------------------------------- */

uint64_t ns_auto_leader(nas *e, const char *fac)
{
    nas_leader_cand *c;
    size_t i, n = 0;
    uint64_t r;
    uint32_t now = nas_net_ms(e);
    if (fac == NULL || fac[0] == '\0' || e->ps.n == 0 || (c = calloc(e->ps.n, sizeof *c)) == NULL)
        return 0;
    for (i = 0; i < e->ps.n; i++) {
        const nas_pr_ent *x = &e->ps.e[i];
        uint8_t k;
        c[n].session = x->session;
        for (k = 0; k < x->r.npos; k++)
            if ((x->r.pos[k].primary || x->r.pos[k].active) && strcmp(x->r.pos[k].radar_facility, fac) == 0)
                c[n].works = 1;
        c[n].controls = x->r.active && x->r.role != NAS_ROLE_OBSERVER;
        c[n].alive = !nas_posrec_stale(&x->r, now);
        n++;
    }
    r = nas_leader_pick(c, n);
    free(c);
    return r;
}

/* The STARS facilities of the positions this session works (primary and
 * active secondaries), each once. */
static size_t my_sfs(nas *e, int out[NAS_SEC_MAX + 1])
{
    const nas_artcc *a = art(e);
    size_t n = 0, i, j;
    const nas_pos *p[NAS_SEC_MAX + 1];
    size_t np = 0;
    if (a == NULL)
        return 0;
    p[np++] = e->pos;
    for (i = 0; i < NAS_SEC_MAX; i++)
        if (e->sec[i].pos != NULL && e->sec[i].active)
            p[np++] = e->sec[i].pos;
    for (i = 0; i < np; i++) {
        int sf;
        if (p[i] == NULL || !p[i]->has_stars || (sf = nas_artcc_stars_facility(a, p[i]->fac)) < 0)
            continue;
        for (j = 0; j < n && out[j] != sf; j++)
            ;
        if (j == n)
            out[n++] = sf;
    }
    return n;
}

/* ---- targets as the automation sees them ------------------------------------------------------ */

typedef struct {
    v2c_aircraft *a;
    nas_ac *x;
    nas_auto_trk t;
    int ground;
    int owner_ti;           /* the owner's TCP (-1: no owner, or not on a STARS position) */
    double dist;            /* ATPA: distance out from the threshold */
} at_trk;

typedef struct {
    nas *e;
    at_trk *v;
    size_t n, cap;
} at_set;

static void at_one(void *ctx, v2c_aircraft *a)
{
    at_set *s = ctx;
    nas *e = s->e;
    nas_ac *x = acx(a);
    at_trk *t;
    v2_pose p;
    double gs;
    if (!is_pilot(a) || !a->have_state || v2c_pose(e->c, a, nas_now(e), &p) != 0)
        return;
    if (s->n == s->cap) {
        size_t nc = s->cap ? s->cap * 2u : 64u;
        at_trk *q = realloc(s->v, nc * sizeof *q);
        if (q == NULL)
            return;
        s->v = q;
        s->cap = nc;
    }
    t = &s->v[s->n++];
    memset(t, 0, sizeof *t);
    t->a = a;
    t->x = x;
    t->t.lat = lat_deg(p.lat);
    t->t.lon = lon_deg(p.lon);
    t->t.has_alt = a->m.disc.xpdr_mode != V2_XPDR_STANDBY;
    t->t.alt_ft = (int)lround((double)p.alt / 30.48);
    gs = sqrt((double)p.vn * (double)p.vn + (double)p.ve * (double)p.ve) / CMS_PER_KT;
    t->t.gs_kt = gs;
    /* a target barely moving has no ground track: its heading stands in */
    t->t.trk_deg = gs >= 1.0 ? atan2((double)p.ve, (double)p.vn) * (180.0 / PI) : (double)p.hdg * (360.0 / 65536.0);
    if (t->t.trk_deg < 0.0)
        t->t.trk_deg += 360.0;
    t->t.vs_fpm = (int)lround((double)p.vu * 60.0 / 30.48);
    t->ground = (a->m.flags & V2_MF_ON_GROUND) != 0;
    t->owner_ti = -1;
    if (x->have_track && x->trk.owner != 0)
        t->owner_ti =
            ns_tcp_of_pos(art(e), nas_pos_of_t(e, x->trk.owner, a->session, x->trk.owner_label, NULL));
}

static void at_gather(nas *e, at_set *s)
{
    memset(s, 0, sizeof *s);
    s->e = e;
    if (e->c != NULL)
        v2c_each(e->c, at_one, s);
}

static int owned_in(const nas_artcc *a, const at_trk *t, int sf)
{
    return t->owner_ti >= 0 && (size_t)t->owner_ti < a->ntcp && a->tcp[t->owner_ti].fac == sf;
}

/* The plan of a target in view (decoded into m): 1, or 0. */
static int plan_of(const nas_ac *x, v2_msg *m)
{
    return x->fp != NULL && v2_msg_decode(slice_make((const char *)x->fp, x->fp_len), m) == V2_MSG_OK;
}

/* Is the target associated with its plan (S-46)? */
static int associated(const v2c_aircraft *a)
{
    const nas_ac *x = acx(a);
    return x != NULL && x->fp != NULL && x->have_track &&
           nas_auto_associated(a->m.disc.xpdr_mode != V2_XPDR_STANDBY, a->m.disc.xpdr_code, x->trk.beacon, x->name,
                               a->label);
}

/* ---- records ------------------------------------------------------------------------------- */

typedef struct {
    nas *e;
    int budget;
} pass;

static int put_rec(pass *ps, const char *fac, uint8_t kind, const char *key, uint64_t subject, const buf *b)
{
    const nas_frec *r = nas_frec_get(ps->e, fac, kind, key);
    if (r != NULL && r->subject == subject && r->len == b->len && memcmp(r->val, b->p, b->len) == 0)
        return 0;
    if (ps->budget <= 0)
        return -1;
    ps->budget--;
    return nas_rec_put(ps->e, fac, kind, key, subject, b);
}

static void del_rec(pass *ps, const char *fac, uint8_t kind, const char *key)
{
    char f[NAS_FREC_FAC_MAX + 1], k[NAS_FREC_KEY_MAX + 1];
    if (ps->budget <= 0)
        return;
    ps->budget--;
    copy_str(f, sizeof f, fac);
    copy_str(k, sizeof k, key);
    nas_frec_del(ps->e, f, kind, k);
}

/* Record keys, copied (the store changes as records go). */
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

static void keys_del(pass *ps, const char *fac, uint8_t kind, keys *s)
{
    char f[NAS_FREC_FAC_MAX + 1];
    size_t i;
    copy_str(f, sizeof f, fac);
    for (i = 0; i < s->n; i++)
        del_rec(ps, f, kind, s->k[i]);
    free(s->k);
    memset(s, 0, sizeof *s);
}

/* ---- conflict alerts -------------------------------------------------------------------------- */

/* Final approach suppression zones: the runways of the facility's internal
 * airports that have an ICAO id. */
static size_t stca_zones(nas *e, int sf, nas_stca_zone **out)
{
    const nas_artcc *a = art(e);
    const nas_fac *f = &a->fac[sf];
    nas_stca_zone *z = NULL;
    size_t n = 0, cap = 0, i, k;
    *out = NULL;
    for (i = 0; i < f->niapt; i++) {
        const nas_airport *ap = nas_navdata_airport(&e->nav, a->ids[f->iapt0 + i]);
        if (ap == NULL || ap->icao[0] == '\0')
            continue;
        for (k = 0; k < ap->nrw; k++) {
            const nas_runway *rw = &e->nav.rw[ap->rw0 + k];
            if (!rw->has_start)
                continue;
            if (n == cap) {
                size_t nc = cap ? cap * 2u : 16u;
                nas_stca_zone *q = realloc(z, nc * sizeof *q);
                if (q == NULL)
                    break;
                z = q;
                cap = nc;
            }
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

static nas_stars_ca_count *ca_count(nas *e, const char *fac, const char *key, int add)
{
    size_t i;
    for (i = 0; i < e->stars.nca; i++)
        if (strcmp(e->stars.ca[i].key, key) == 0 && strcmp(e->stars.ca[i].fac, fac) == 0)
            return &e->stars.ca[i];
    if (!add || e->stars.nca == NAS_STARS_CA_MAX)
        return NULL;
    memset(&e->stars.ca[e->stars.nca], 0, sizeof e->stars.ca[0]);
    copy_str(e->stars.ca[e->stars.nca].key, sizeof e->stars.ca[0].key, key);
    copy_str(e->stars.ca[e->stars.nca].fac, sizeof e->stars.ca[0].fac, fac);
    return &e->stars.ca[e->stars.nca++];
}

static void ca_forget(nas *e, nas_stars_ca_count *c) { *c = e->stars.ca[--e->stars.nca]; }

static void ca_key(const char *x, const char *y, char key[36])
{
    const char *a = strcmp(x, y) < 0 ? x : y, *b = a == x ? y : x;
    nas_cat(key, 36, a, "/", b, (const char *)NULL);
}

static void stca_pass(pass *ps, int sf, const at_set *s)
{
    nas *e = ps->e;
    const nas_artcc *a = art(e);
    const char *fac = a->fac[sf].id;
    nas_stca_zone *z;
    size_t nz = stca_zones(e, sf, &z), i, j;
    unsigned char *skip = calloc(s->n ? s->n : 1u, 1);
    char (*found)[36] = NULL;
    size_t nfound = 0, capfound = 0;
    if (skip == NULL) {
        free(z);
        return;
    }
    for (i = 0; i < s->n; i++) {
        nas_trackrec r;
        const at_trk *t = &s->v[i];
        skip[i] = (unsigned char)(!t->t.has_alt || t->ground || in_zones(z, nz, &t->t) ||
                                  (nas_trk_get(e, t->a->label, &r) && r.ca_off));
    }
    for (i = 0; i < s->n; i++) {
        if (skip[i])
            continue;
        for (j = i + 1u; j < s->n; j++) {
            char key[36];
            buf b;
            nas_carec cr;
            const nas_frec *old;
            if (skip[j] || !(owned_in(a, &s->v[i], sf) || owned_in(a, &s->v[j], sf)) ||
                !nas_stca_conflict(&s->v[i].t, &s->v[j].t))
                continue;
            ca_key(s->v[i].x->id, s->v[j].x->id, key);
            if (nfound == capfound) {
                size_t nc = capfound ? capfound * 2u : 16u;
                char (*q)[36] = realloc(found, nc * sizeof *q);
                if (q == NULL)
                    continue;
                found = q;
                capfound = nc;
            }
            copy_str(found[nfound++], 36, key);
            {
                nas_stars_ca_count *c = ca_count(e, fac, key, 0);
                if (c != NULL)
                    ca_forget(e, c);
            }
            old = nas_frec_get(e, fac, NAS_FK_STARS_CA, key);
            if (old != NULL && nas_read_carec(slice_make((const char *)old->val, old->len), &cr) == 0)
                continue; /* already up */
            memset(&cr, 0, sizeof cr);
            copy_str(cr.a, sizeof cr.a, strcmp(s->v[i].x->id, s->v[j].x->id) < 0 ? s->v[i].x->id : s->v[j].x->id);
            copy_str(cr.b, sizeof cr.b, strcmp(cr.a, s->v[i].x->id) == 0 ? s->v[j].x->id : s->v[i].x->id);
            cr.since_ms = nas_net_ms(e);
            buf_init(&b, 128);
            nas_put_carec(&b, &cr);
            if (put_rec(ps, fac, NAS_FK_STARS_CA, key, s->v[i].a->session, &b) == 0)
                log_info("nas: %s: conflict alert %s / %s", fac, s->v[i].a->label, s->v[j].a->label);
            buf_free(&b);
        }
    }
    /* pairs no longer in conflict: gone after CA_CLEAR_PASSES clear passes */
    {
        keys gone;
        memset(&gone, 0, sizeof gone);
        for (i = 0; i < nas_frec_count(e); i++) {
            const nas_frec *r = nas_frec_at(e, i);
            nas_stars_ca_count *c;
            size_t k;
            if (r->kind != NAS_FK_STARS_CA || strcmp(r->fac, fac) != 0)
                continue;
            for (k = 0; k < nfound && strcmp(found[k], r->key) != 0; k++)
                ;
            if (k < nfound)
                continue;
            c = ca_count(e, fac, r->key, 1);
            if (c == NULL || ++c->clear >= CA_CLEAR_PASSES) {
                if (c != NULL)
                    ca_forget(e, c);
                keys_add(&gone, r->key);
            }
        }
        keys_del(ps, fac, NAS_FK_STARS_CA, &gone);
    }
    /* counts of pairs whose records are gone */
    for (i = 0; i < e->stars.nca;) {
        if (strcmp(e->stars.ca[i].fac, fac) == 0 && nas_frec_get(e, fac, NAS_FK_STARS_CA, e->stars.ca[i].key) == NULL)
            ca_forget(e, &e->stars.ca[i]);
        else
            i++;
    }
    free(found);
    free(skip);
    free(z);
}

/* ---- ATPA --------------------------------------------------------------------------------------- */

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
static double atpa_course(nas *e, const nas_atpa_vol *v)
{
    const nas_airport *ap = nas_navdata_airport(&e->nav, v->airport);
    double best = -1.0, bd = 31.0;
    size_t k;
    for (k = 0; ap != NULL && k < ap->nrw; k++) {
        const nas_runway *rw = &e->nav.rw[ap->rw0 + k];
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
static int atpa_sp(const nas_artcc *a, const nas_atpa_vol *v, const nas_ac *x, const nas_trackrec *r)
{
    size_t k;
    int out = 0;
    if (!x->have_track)
        return 0;
    for (k = 0; k < v->nsp; k++) {
        const nas_atpa_sp *s = &a->atpasp[v->sp0 + k];
        const char *sp = s->sp2 ? x->trk.scratchpad2 : nas_sp1_visible(x->trk.scratchpad, r);
        if (!sp_is(sp, s->entry))
            continue;
        if (!s->ineligible)
            return 1;
        out = 2;
    }
    return out;
}

static void wake_of(nas *e, const nas_ac *x, nas_wake *w)
{
    v2_msg m;
    memset(w, 0, sizeof *w);
    if (plan_of(x, &m)) {
        char acft[40], type[8];
        const nas_actype *t;
        copy_slice(acft, sizeof acft, m.u.fp.plan.aircraft);
        nas_actype_of(acft, type);
        w->b757 = strcmp(type, "B752") == 0 || strcmp(type, "B753") == 0;
        if ((t = nas_acdata_find(&e->ac, acft)) != NULL) {
            w->cwt = t->cwt;
            w->weight = t->weight;
            if (w->weight == 0) /* the ICAO category, where the FAA class is not known */
                w->weight = t->wtc == 'J' ? 'J' : t->wtc == 'H' ? 'H' : t->wtc == 'M' ? 'L' : t->wtc == 'L' ? 'S' : 0;
        }
    }
}

static int by_dist(const void *x, const void *y)
{
    const at_trk *p = *(const at_trk *const *)x, *q = *(const at_trk *const *)y;
    if (p->dist != q->dist)
        return p->dist < q->dist ? -1 : 1;
    return strcmp(p->x->id, q->x->id);
}

static void atpa_pass(pass *ps, int sf, at_set *s)
{
    nas *e = ps->e;
    const nas_artcc *a = art(e);
    const char *fac = a->fac[sf].id;
    unsigned char *done = calloc(s->n ? s->n : 1u, 1);
    at_trk **in = calloc(s->n ? s->n : 1u, sizeof *in);
    size_t vi, i;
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
        g.course_deg = atpa_course(e, v);
        g.length_nm = v->length_nm;
        g.left_nm = (double)v->width_l_ft / FT_PER_NM;
        g.right_nm = (double)v->width_r_ft / FT_PER_NM;
        g.floor_ft = v->floor_ft;
        g.ceiling_ft = v->ceiling_ft;
        g.max_dev = v->max_dev;
        for (i = 0; i < s->n; i++) {
            at_trk *t = &s->v[i];
            nas_trackrec r;
            size_t k;
            int ex = 0;
            if (t->ground || (t->dist = nas_atpa_inside(&g, &t->t)) < 0.0)
                continue;
            (void)nas_trk_get(e, t->a->label, &r);
            if (atpa_sp(a, v, t->x, &r) == 1)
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
        inel = calloc(n, 1);
        if (inel == NULL)
            continue;
        for (i = 0; i < n; i++) {
            nas_trackrec r;
            (void)nas_trk_get(e, in[i]->a->label, &r);
            inel[i] = (unsigned char)(atpa_sp(a, v, in[i]->x, &r) == 2);
        }
        for (i = 1; i < n; i++) {
            at_trk *f = in[i], *l = in[i - 1u];
            nas_wake wf, wl;
            nas_atparec ar;
            double req;
            buf b;
            size_t idx = (size_t)(f - s->v);
            if (inel[i] || done[idx] || !f->x->have_track || f->x->trk.owner == 0)
                continue;
            done[idx] = 1;
            wake_of(e, f->x, &wf);
            wake_of(e, l->x, &wl);
            req = nas_atpa_required(a->fac[sf].recat, &wl, &wf, v->rs_on && v->rs_nm > 0.0 && f->dist <= v->rs_nm);
            memset(&ar, 0, sizeof ar);
            copy_str(ar.lead, sizeof ar.lead, l->x->id);
            ar.sep10 = (uint16_t)lround(req * 10.0);
            ar.status = (uint8_t)nas_atpa_status(&f->t, &l->t, req);
            copy_str(ar.volume, sizeof ar.volume, v->id);
            buf_init(&b, 128);
            nas_put_atparec(&b, &ar);
            (void)put_rec(ps, fac, NAS_FK_STARS_ATPA, f->x->id, f->a->session, &b);
            buf_free(&b);
        }
        free(inel);
    }
    /* trailing tracks no longer: their records go */
    {
        keys gone;
        memset(&gone, 0, sizeof gone);
        for (i = 0; i < nas_frec_count(e); i++) {
            const nas_frec *r = nas_frec_at(e, i);
            size_t k;
            if (r->kind != NAS_FK_STARS_ATPA || strcmp(r->fac, fac) != 0)
                continue;
            for (k = 0; k < s->n && !(done[k] && strcmp(s->v[k].x->id, r->key) == 0); k++)
                ;
            if (k == s->n)
                keys_add(&gone, r->key);
        }
        keys_del(ps, fac, NAS_FK_STARS_ATPA, &gone);
    }
    free(done);
    free(in);
}

/* ---- line numbers -------------------------------------------------------------------------------- */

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
    if (s->n == s->cap) {
        size_t nc = s->cap ? s->cap * 2u : 32u;
        char (*q)[16] = realloc(s->aid, nc * sizeof *q);
        if (q == NULL)
            return;
        s->aid = q;
        s->cap = nc;
    }
    copy_str(s->aid[s->n++], 16, aid);
}

static int aid_has(const aid_set *s, const char *aid)
{
    size_t i;
    for (i = 0; i < s->n; i++)
        if (strcmp(s->aid[i], aid) == 0)
            return 1;
    return 0;
}

/* Is an airport one of the SSA airports of facility sf? */
static int ssa_airport(nas *e, int sf, const char *id)
{
    const nas_artcc *a = art(e);
    size_t i, k;
    for (i = 0; id[0] && i < a->narea; i++)
        if (a->area[i].fac == sf)
            for (k = 0; k < a->area[i].nssa; k++)
                if (nas_same_airport(e, a->ids[a->area[i].ssa0 + k], id))
                    return 1;
    return 0;
}

/* Is a target near a tower list's airport it is bound for? */
static int tower_listed(nas *e, int sf, const at_trk *t, const char *dest)
{
    const nas_artcc *a = art(e);
    size_t i;
    int k;
    for (i = 0; dest[0] && i < a->narea; i++) {
        if (a->area[i].fac != sf)
            continue;
        for (k = 0; k < a->area[i].ntwr; k++) {
            const nas_airport *ap;
            if (!nas_same_airport(e, a->area[i].twr_apt[k], dest) ||
                (ap = nas_navdata_airport(&e->nav, a->area[i].twr_apt[k])) == NULL || !ap->has_loc)
                continue;
            if (nas_geo_nm(t->t.lat, t->t.lon, ap->loc.lat, ap->loc.lon) <= (double)a->area[i].twr_range[k])
                return 1;
        }
    }
    return 0;
}

/* The flights on any list of facility sf, or tracked in it (D-08). */
static void line_members(nas *e, int sf, const at_set *s, aid_set *m)
{
    const nas_artcc *a = art(e);
    const char *fac = a->fac[sf].id;
    size_t i;
    /* tracked in the facility, and arrivals near a tower list's airport */
    for (i = 0; i < s->n; i++) {
        const at_trk *t = &s->v[i];
        v2_msg pm;
        if (owned_in(a, t, sf))
            aid_add(m, t->x->name);
        if (plan_of(t->x, &pm)) {
            char dest[9];
            copy_slice(dest, sizeof dest, pm.u.fp.plan.dest);
            if (tower_listed(e, sf, t, dest))
                aid_add(m, t->x->name);
        }
    }
    /* the TAB and VFR lists: plans departing an SSA airport, not tracked */
    for (i = 0; i < e->pl.n; i++) {
        const nas_plan *p = &e->pl.p[i];
        v2c_aircraft *ac = nas_find_label(e, p->label);
        const nas_ac *x = is_pilot(ac) ? acx(ac) : NULL;
        int tracked = x != NULL && x->have_track && x->trk.owner != 0, proposed;
        v2_msg pm;
        char alt[16];
        if (tracked || nas_plan_network_vfr(p) || !ssa_airport(e, sf, p->dep))
            continue;
        proposed = !nas_plan_activated(e, ac, p->label, p->dep);
        if (proposed) {
            aid_add(m, p->label); /* TAB */
            continue;
        }
        if (v2_msg_decode(slice_make((const char *)p->msg, p->len), &pm) != V2_MSG_OK)
            continue;
        copy_slice(alt, sizeof alt, pm.u.fp.plan.alt);
        if (strncmp(alt, "VFR", 3) == 0 && x != NULL && x->have_track && x->trk.beacon <= 07777u)
            aid_add(m, p->label); /* VFR: a target with a code */
    }
    /* coasting tracks and coordination list entries */
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        const char *slash;
        nas_coastrec c;
        if (strcmp(r->fac, fac) != 0)
            continue;
        if (r->kind == NAS_FK_STARS_COAST && nas_read_coastrec(slice_make((const char *)r->val, r->len), &c) == 0)
            aid_add(m, c.aid);
        else if (r->kind == NAS_FK_STARS_COORD && (slash = strchr(r->key, '/')) != NULL && slash[1] != '#')
            aid_add(m, slash + 1);
    }
}

typedef struct {
    char key[NAS_FREC_KEY_MAX + 1];
    nas_linerec l;
} line_ent;

static void line_pass(pass *ps, int sf, const at_set *s)
{
    nas *e = ps->e;
    const nas_artcc *a = art(e);
    const char *fac = a->fac[sf].id;
    aid_set m;
    line_ent *v = NULL;
    size_t n = 0, cap = 0, i, j;
    unsigned char used[NAS_LINE_MAX + 1];
    uint32_t now = nas_net_ms(e);
    memset(&m, 0, sizeof m);
    memset(used, 0, sizeof used);
    line_members(e, sf, s, &m);
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        if (r->kind != NAS_FK_STARS_LINE || strcmp(r->fac, fac) != 0)
            continue;
        if (n == cap) {
            size_t nc = cap ? cap * 2u : 32u;
            line_ent *q = realloc(v, nc * sizeof *q);
            if (q == NULL)
                break;
            v = q;
            cap = nc;
        }
        if (nas_read_linerec(slice_make((const char *)r->val, r->len), &v[n].l) == 0) {
            copy_str(v[n].key, sizeof v[n].key, r->key);
            n++;
        }
    }
    /* a number two flights hold (two leaders for a moment): the older keeps it */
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
        if (!member && l.free_ms != 0 && (uint32_t)(now - l.free_ms) >= hold_ms(e)) {
            del_rec(ps, fac, NAS_FK_STARS_LINE, v[i].key);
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
        (void)put_rec(ps, fac, NAS_FK_STARS_LINE, v[i].key, 0, &b);
        buf_free(&b);
    }
    /* flights that have none yet */
    for (i = 0; i < m.n && ps->budget > 0; i++) {
        nas_linerec l;
        buf b;
        if (nas_frec_get(e, fac, NAS_FK_STARS_LINE, m.aid[i]) != NULL)
            continue;
        memset(&l, 0, sizeof l);
        l.number = (uint8_t)nas_line_alloc(used);
        if (l.number == 0)
            break; /* all 99 in use */
        used[l.number] = 1;
        l.at_ms = now ? now : 1u;
        buf_init(&b, 64);
        nas_put_linerec(&b, &l);
        if (put_rec(ps, fac, NAS_FK_STARS_LINE, m.aid[i], 0, &b) == 0)
            log_info("nas: %s: line number %d for %s", fac, l.number, m.aid[i]);
        buf_free(&b);
    }
    free(v);
    free(m.aid);
}

int ns_line_aid(nas *e, int number, char aid[16])
{
    const nas_artcc *a = art(e);
    int sf = shown_sf(e);
    size_t i;
    aid[0] = '\0';
    if (sf < 0 || number < 1 || number > NAS_LINE_MAX)
        return 0;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        nas_linerec l;
        if (r->kind == NAS_FK_STARS_LINE && strcmp(r->fac, a->fac[sf].id) == 0 &&
            nas_read_linerec(slice_make((const char *)r->val, r->len), &l) == 0 && l.number == number) {
            copy_str(aid, 16, r->key);
            return 1;
        }
    }
    return 0;
}

/* ---- scratchpad rules ------------------------------------------------------------------------- */

/* Does rule apply to a departure from dep (its airports; none listed: the
 * facility's internal airports)? */
static int rule_airport(nas *e, const nas_sp_rule *r, int sf, const char *dep)
{
    const nas_artcc *a = art(e);
    size_t k;
    if (r->napt == 0) {
        for (k = 0; k < a->fac[sf].niapt; k++)
            if (nas_same_airport(e, a->ids[a->fac[sf].iapt0 + k], dep))
                return 1;
        return 0;
    }
    for (k = 0; k < r->napt; k++)
        if (nas_same_airport(e, a->ids[r->apt0 + k], dep))
            return 1;
    return 0;
}

static void sprule_one(pass *ps, int sf, const at_trk *t)
{
    nas *e = ps->e;
    const nas_artcc *a = art(e);
    v2_msg pm;
    nas_trackrec r;
    char dep[9], route[256], alt[16];
    int which, change = 0, cruise;
    if (!associated(t->a) || !plan_of(t->x, &pm))
        return;
    copy_slice(dep, sizeof dep, pm.u.fp.plan.dep);
    copy_slice(route, sizeof route, pm.u.fp.plan.route);
    copy_slice(alt, sizeof alt, pm.u.fp.plan.alt);
    cruise = nas_cruise_100ft(alt);
    (void)nas_trk_get(e, t->a->label, &r);
    for (which = 0; which < 2; which++) {
        size_t k;
        int any = 0;
        const nas_sp_rule *hit = NULL;
        if (r.sprules & (1u << which))
            continue;
        for (k = 0; k < a->nsprule; k++) {
            const nas_sp_rule *x = &a->sprule[k];
            if (x->fac != sf || x->secondary != which || !rule_airport(e, x, sf, dep))
                continue;
            any = 1;
            if (hit == NULL && nas_sprule_match(x, route, cruise))
                hit = x;
        }
        if (!any)
            continue; /* no rule for this airport: nothing to apply, now or later */
        if (ps->budget <= 1)
            return;
        r.sprules = (uint8_t)(r.sprules | (1u << which));
        change = 1;
        if (hit != NULL) {
            char text[16];
            const char *cur = which ? t->x->trk.scratchpad2 : nas_sp1_visible(t->x->trk.scratchpad, &r);
            nas_sprule_text(hit, cruise, text, sizeof text);
            if (cur[0] == '\0' && text[0]) {
                ps->budget--;
                if (nas_send_atc_data(e, which ? V2_ATC_SCRATCHPAD2 : V2_ATC_SCRATCHPAD, t->a->session, text) == 0)
                    log_info("nas: %s: scratchpad %d %s for %s (rule)", a->fac[sf].id, which + 1, text, t->a->label);
            }
        }
    }
    if (change) {
        ps->budget--;
        (void)nas_trk_put(e, t->a->label, t->a->session, &r);
    }
}

/* ---- coasting tracks ------------------------------------------------------------------------------ */

static int coast_of(const nas_frec *r, nas_coastrec *c)
{
    return r->kind == NAS_FK_STARS_COAST && nas_read_coastrec(slice_make((const char *)r->val, r->len), c) == 0;
}

/* A target in view with this callsign that someone tracks, other than the
 * coasting track's own (id: the one that left, still in view a moment
 * where the news of its leaving is late). */
static int tracked_live(nas *e, const char *aid, const char *id)
{
    v2c_aircraft *a = nas_find_name(e, aid);
    return is_pilot(a) && strcmp(acx(a)->id, id) != 0 && acx(a)->have_track && acx(a)->trk.owner != 0;
}

/* The leader: coasting tracks that are over. */
static void coast_pass(pass *ps, int sf)
{
    nas *e = ps->e;
    const char *fac = art(e)->fac[sf].id;
    uint32_t now = nas_net_ms(e);
    size_t i;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        nas_coastrec c;
        v2c_aircraft *same;
        if (strcmp(r->fac, fac) != 0 || !coast_of(r, &c))
            continue;
        same = nas_find_id(e, r->key);
        /* over; taken back under another track; or its own target is back
         * (a resumed session: not the leaving one seen late) */
        if (nas_coast_phase(c.start_ms, now, list_ms(e), keep_ms(e)) == 0 || tracked_live(e, c.aid, r->key) ||
            (is_pilot(same) && same->have_state && (int32_t)(now - c.start_ms) >= COAST_LATE_MS)) {
            del_rec(ps, fac, NAS_FK_STARS_COAST, r->key);
            break;
        }
        /* an owner with no engine cannot take its target back: the coast
         * ends when the target returns */
        if (nas_pr_of(e, c.owner) == NULL && c.owner != e->self) {
            v2c_aircraft *a = nas_find_name(e, c.aid);
            if (is_pilot(a) && a->have_state && a->m.disc.xpdr_mode != V2_XPDR_STANDBY &&
                c.code <= 07777u && a->m.disc.xpdr_code == c.code) {
                del_rec(ps, fac, NAS_FK_STARS_COAST, r->key);
                break;
            }
        }
    }
}

/* Every engine: the coasting tracks its controller owns re-correlate with
 * their target when it returns with the same callsign, squawking the code
 * assigned (S-32). */
static void coast_recorrelate(nas *e)
{
    size_t i;
    if (!e->active || strcmp(e->role, "Observer") == 0)
        return;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        nas_coastrec c;
        v2c_aircraft *a;
        nas_ac *x;
        char fac[NAS_FREC_FAC_MAX + 1], key[NAS_FREC_KEY_MAX + 1];
        if (!coast_of(r, &c) || c.owner != e->self || c.code > 07777u)
            continue;
        a = nas_find_name(e, c.aid);
        if (!is_pilot(a) || !a->have_state || nas_find_id(e, r->key) == a)
            continue;
        x = acx(a);
        if (!nas_auto_associated(a->m.disc.xpdr_mode != V2_XPDR_STANDBY, a->m.disc.xpdr_code, c.code, x->name, c.aid))
            continue;
        if (x->have_track && x->trk.owner != 0 && x->trk.owner != e->self)
            continue; /* someone else has it: the leader ends the coast */
        copy_str(fac, sizeof fac, r->fac);
        copy_str(key, sizeof key, r->key);
        if (!x->have_track || x->trk.owner != e->self) {
            char code[8];
            if (nas_send_atc_data(e, V2_ATC_INIT_TRACK, a->session, NULL) != 0)
                return;
            nas_sec_took(e, NULL, a->session);
            (void)nas_dec(code, sizeof code, (long long)(((c.code >> 9) & 7u) * 1000u + ((c.code >> 6) & 7u) * 100u +
                                                         ((c.code >> 3) & 7u) * 10u + (c.code & 7u)),
                          4);
            if (!x->have_track || x->trk.beacon != c.code)
                (void)nas_send_atc_data(e, V2_ATC_BEACON, a->session, code);
            if (c.sp1[0] && !(x->have_track && x->trk.scratchpad[0]))
                (void)nas_sp1_write(e, a, c.sp1);
            if (c.sp2[0] && !(x->have_track && x->trk.scratchpad2[0]))
                (void)nas_send_atc_data(e, V2_ATC_SCRATCHPAD2, a->session, c.sp2);
            if (c.temp_alt > 0 && !(x->have_track && x->trk.temp_alt > 0)) {
                char ft[12];
                (void)nas_dec(ft, sizeof ft, (long long)c.temp_alt * 100, 0);
                (void)nas_send_atc_data(e, V2_ATC_TEMP_ALT, a->session, ft);
            }
            if (c.voice[0] && !(x->have_track && x->trk.voice[0]))
                (void)nas_send_atc_data(e, V2_ATC_VOICE_TYPE, a->session, c.voice);
            log_info("nas: %s: %s re-correlated with its coasting track", e->callsign, a->label);
        }
        nas_frec_del(e, fac, NAS_FK_STARS_COAST, key);
        return; /* the store changed: the rest next pass */
    }
}

/* Is a lost target's track to coast (V2_UNBIND_*: it left the network)?
 * The writer: the owner's engine, or the leader for an owner with none. */
static void coast_begin(nas *e, v2c_aircraft *a, int why)
{
    const nas_artcc *ar = art(e);
    nas_ac *x = acx(a);
    nas_coastrec c;
    nas_trackrec r;
    int ti, sf;
    v2_pose p;
    double gs, trk;
    buf b;
    if (ar == NULL || e->self == 0 || e->state != NAS_S_ONLINE || !is_pilot(a) || !a->have_state ||
        !x->have_track || x->trk.owner == 0 ||
        !(why == V2_UNBIND_LOGOFF || why == V2_UNBIND_KILLED || why == V2_UNBIND_TIMEOUT))
        return;
    ti = ns_tcp_of_pos(ar, nas_pos_of_t(e, x->trk.owner, a->session, x->trk.owner_label, NULL));
    if (ti < 0 || (sf = ar->tcp[ti].fac) < 0)
        return;
    if (x->trk.owner != e->self &&
        (nas_pr_of(e, x->trk.owner) != NULL || ns_auto_leader(e, ar->fac[sf].id) != e->self))
        return;
    if (v2c_pose(e->c, a, nas_now(e), &p) != 0)
        return;
    memset(&c, 0, sizeof c);
    copy_str(c.aid, sizeof c.aid, x->name);
    c.lat = lat_deg(p.lat);
    c.lon = lon_deg(p.lon);
    c.has_alt = a->m.disc.xpdr_mode != V2_XPDR_STANDBY;
    c.alt_ft = (int32_t)lround((double)p.alt / 30.48);
    gs = sqrt((double)p.vn * (double)p.vn + (double)p.ve * (double)p.ve) / CMS_PER_KT;
    trk = gs >= 1.0 ? atan2((double)p.ve, (double)p.vn) * (180.0 / PI) : 0.0;
    c.gs_kt = (uint16_t)(gs < 5000.0 ? lround(gs) : 5000);
    c.trk_deg = trk < 0.0 ? trk + 360.0 : trk;
    c.start_ms = nas_net_ms(e);
    c.owner = x->trk.owner;
    copy_str(c.owner_label, sizeof c.owner_label, x->trk.owner_label);
    c.code = x->trk.beacon;
    (void)nas_trk_get(e, a->label, &r);
    copy_str(c.sp1, sizeof c.sp1, nas_sp1_visible(x->trk.scratchpad, &r));
    copy_str(c.sp2, sizeof c.sp2, x->trk.scratchpad2);
    c.temp_alt = x->trk.temp_alt > 0 ? (int16_t)((x->trk.temp_alt + 50u) / 100u) : (int16_t)-1;
    copy_str(c.voice, sizeof c.voice, x->trk.voice);
    buf_init(&b, 256);
    nas_put_coastrec(&b, &c);
    if (nas_rec_put(e, ar->fac[sf].id, NAS_FK_STARS_COAST, x->id, c.owner, &b) == 0)
        log_info("nas: %s: %s coasts (its target left)", ar->fac[sf].id, a->label);
    buf_free(&b);
}

/* ---- showing coasting tracks ---------------------------------------------------------------------- */

typedef struct {
    nas_stars_track t;
    nas_owner_buf owner;
    nas_coastrec c;
} coast_trk;

/* Is a coast record shown to the client (its facility's, in a phase, no
 * live target in its place)? */
static int coast_shown(nas *e, const nas_frec *r, nas_coastrec *c, int *phase)
{
    const nas_artcc *a = art(e);
    int sf = shown_sf(e);
    v2c_aircraft *same;
    if (sf < 0 || strcmp(r->fac, a->fac[sf].id) != 0 || !coast_of(r, c))
        return 0;
    *phase = nas_coast_phase(c->start_ms, nas_net_ms(e), list_ms(e), keep_ms(e));
    if (*phase == 0)
        return 0;
    same = nas_find_id(e, r->key);
    if (is_pilot(same) && same->have_state)
        return 0; /* the target is back under its own track */
    return !tracked_live(e, c->aid, r->key); /* never two tracked tracks for one callsign */
}

static void coast_fill(nas *e, const nas_frec *r, int phase, coast_trk *s)
{
    nas_stars_track *t = &s->t;
    nas_auto_trk at;
    double age, lat, lon;
    int alt;
    uint32_t el = nas_net_ms(e) - s->c.start_ms;
    memset(t, 0, sizeof *t);
    t->id = r->key;
    t->aircraft_id = s->c.aid;
    t->coast = phase == 2 ? NAS_COAST_2 : NAS_COAST_1;
    /* on along the last ground track and speed while it coasts; suspended,
     * it stays where it was then */
    if ((int32_t)el < 0)
        el = 0;
    if (el > list_ms(e))
        el = list_ms(e);
    age = (double)el / 1000.0;
    memset(&at, 0, sizeof at);
    at.lat = s->c.lat;
    at.lon = s->c.lon;
    at.alt_ft = s->c.alt_ft;
    at.gs_kt = (double)s->c.gs_kt;
    at.trk_deg = s->c.trk_deg;
    nas_auto_ahead(&at, age, &lat, &lon, &alt);
    t->lat = lat;
    t->lon = lon;
    if (s->c.has_alt) {
        t->has_alt = 1;
        t->alt = nas_display_alt(s->c.alt_ft, e->stars.altim);
    }
    t->has_gs = 1;
    t->gs = s->c.gs_kt;
    t->has_trk = 1;
    t->trk = s->c.trk_deg;
    t->voice = s->c.voice[0] == 'v' || s->c.voice[0] == 'V'   ? NAS_VOICE_FULL
               : s->c.voice[0] == 'r' || s->c.voice[0] == 'R' ? NAS_VOICE_RECEIVE
               : s->c.voice[0] == 't' || s->c.voice[0] == 'T' ? NAS_VOICE_TEXT
                                                              : NAS_VOICE_UNKNOWN;
    if (s->c.temp_alt > 0) {
        t->has_temp = 1;
        t->temp = s->c.temp_alt;
    }
    t->sp1 = s->c.sp1[0] ? s->c.sp1 : NULL;
    t->sp2 = s->c.sp2[0] ? s->c.sp2 : NULL;
    if (s->c.owner != 0) {
        nas_owner_of(e, s->c.owner, s->c.owner_label, &s->owner);
        t->owner = &s->owner.o;
    }
}

size_t ns_coast_count(nas *e)
{
    size_t i, n = 0;
    for (i = 0; i < nas_frec_count(e); i++) {
        nas_coastrec c;
        int ph;
        n += (size_t)coast_shown(e, nas_frec_at(e, i), &c, &ph);
    }
    return n;
}

void ns_coast_put_tracks(nas *e, buf *b)
{
    size_t i;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        coast_trk s;
        int ph;
        if (!coast_shown(e, r, &s.c, &ph))
            continue;
        coast_fill(e, r, ph, &s);
        nas_put_stars_track(b, &s.t, NAS_ENC_HUB);
    }
}

/* Every coasting track to every StarsTracks subscription (a scan). */
static void coast_push_all(nas *e)
{
    nas_conn *c = e->owner;
    size_t n, i;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || !has_sub(c, "StarsTracks") || (n = ns_coast_count(e)) == 0)
        return;
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, "StarsTracks") != 0)
            continue;
        b = nas_call(c, "ReceiveStarsTracks", 2);
        nas_topic_put(b, &c->subs[i]);
        mp_array(b, (uint32_t)n);
        ns_coast_put_tracks(e, b);
        nas_call_send(c);
    }
}

static void delete_track(nas *e, const char *id)
{
    nas_conn *c = e->owner;
    size_t i;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE)
        return;
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, "StarsTracks") != 0)
            continue;
        b = nas_call(c, "DeleteStarsTracks", 2);
        nas_topic_put(b, &c->subs[i]);
        mp_array(b, 1);
        mp_str(b, id);
        nas_call_send(c);
    }
}

static void lost_drop(nas *e, const char *id)
{
    size_t i;
    for (i = 0; i < e->stars.nlost; i++)
        if (strcmp(e->stars.lost[i].id, id) == 0) {
            e->stars.lost[i] = e->stars.lost[--e->stars.nlost];
            return;
        }
}

/* A coasting track changed: shown, or gone (unless its target is back). */
static void coast_push(nas *e, const nas_frec *r, int del)
{
    nas_coastrec c;
    int ph;
    v2c_aircraft *same;
    if (!del && coast_shown(e, r, &c, &ph)) {
        nas_conn *k = e->owner;
        size_t i;
        lost_drop(e, r->key);
        if (!nas_can_call(k) || e->state != NAS_S_ONLINE)
            return;
        for (i = 0; i < k->nsubs; i++) {
            coast_trk s;
            buf *b;
            if (strcmp(k->subs[i].category, "StarsTracks") != 0)
                continue;
            s.c = c;
            coast_fill(e, r, ph, &s);
            b = nas_call(k, "ReceiveStarsTracks", 2);
            nas_topic_put(b, &k->subs[i]);
            mp_array(b, 1);
            nas_put_stars_track(b, &s.t, NAS_ENC_HUB);
            nas_call_send(k);
        }
        return;
    }
    if (shown_sf(e) < 0 || strcmp(r->fac, art(e)->fac[shown_sf(e)].id) != 0)
        return;
    same = nas_find_id(e, r->key);
    if (is_pilot(same) && same->have_state)
        ns_push_one(e, same);
    else
        delete_track(e, r->key);
}

int ns_coast_get(nas *e, const char *id, nas_coastrec *c, char fac[NAS_FREC_FAC_MAX + 1])
{
    size_t i;
    for (i = 0; id != NULL && id[0] && i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        if (r->kind == NAS_FK_STARS_COAST && strcmp(r->key, id) == 0 && coast_of(r, c)) {
            copy_str(fac, NAS_FREC_FAC_MAX + 1, r->fac);
            return 1;
        }
    }
    return 0;
}

int ns_coast_by_aid(nas *e, const char *aid, char id[17], nas_coastrec *c, char fac[NAS_FREC_FAC_MAX + 1])
{
    size_t i;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        if (coast_of(r, c) && strcmp(c->aid, aid) == 0) {
            copy_str(id, 17, r->key);
            copy_str(fac, NAS_FREC_FAC_MAX + 1, r->fac);
            return 1;
        }
    }
    return 0;
}

/* ---- the display's lost targets ------------------------------------------------------------------- */

int ns_auto_unbind(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    nas_coastrec c;
    char fac[NAS_FREC_FAC_MAX + 1];
    int why = e->unbind_why;
    if (!is_pilot(a))
        return 0;
    coast_begin(e, a, why);
    if (ns_coast_get(e, x->id, &c, fac))
        return 1; /* shown as coasting already (its record says how) */
    /* A tracked target that left: its track stays a moment for the coast
     * record its owner's engine writes. */
    if (x->have_track && x->trk.owner != 0 && x->stars.gen != 0 && x->stars.gen == e->stars.gen &&
        (why == V2_UNBIND_LOGOFF || why == V2_UNBIND_KILLED || why == V2_UNBIND_TIMEOUT) &&
        e->stars.nlost < NAS_STARS_LOST_MAX) {
        nas_stars_lost *l = &e->stars.lost[e->stars.nlost++];
        copy_str(l->id, sizeof l->id, x->id);
        l->until = nas_now(e) + LOST_GRACE_US;
        return 1;
    }
    return 0;
}

static void lost_expire(nas *e, uint64_t now)
{
    size_t i;
    for (i = 0; i < e->stars.nlost;) {
        nas_stars_lost *l = &e->stars.lost[i];
        nas_coastrec c;
        char fac[NAS_FREC_FAC_MAX + 1];
        v2c_aircraft *same;
        if (now < l->until) {
            i++;
            continue;
        }
        same = nas_find_id(e, l->id);
        if (!(is_pilot(same) && same->have_state) && !ns_coast_get(e, l->id, &c, fac))
            delete_track(e, l->id);
        *l = e->stars.lost[--e->stars.nlost];
    }
}

/* ---- what a track shows ------------------------------------------------------------------------- */

static uint16_t code_spcs(uint16_t code)
{
    switch (code) {
    case 07500: return NAS_SPC_HJ;
    case 07600: return NAS_SPC_RF;
    case 07700: return NAS_SPC_EM;
    case 07777: return NAS_SPC_MI;
    case 07400: return NAS_SPC_LL;
    default: return 0;
    }
}

void ns_auto_fill(nas *e, v2c_aircraft *a, nas_stars_track *t, ns_auto_buf *ab)
{
    const nas_artcc *ar = art(e);
    nas_ac *x = acx(a);
    int sf = shown_sf(e), modec = a->m.disc.xpdr_mode != V2_XPDR_STANDBY;
    const nas_frec *r;
    nas_atparec ap;
    size_t k;
    if (modec) {
        t->adsb = 1; /* every aircraft of the network reports its id */
        t->spcs |= code_spcs(a->m.disc.xpdr_code);
    }
    if (t->has_alt && e->c != NULL) {
        v2_pose p;
        if (v2c_pose(e->c, a, nas_now(e), &p) == 0)
            t->alt = nas_display_alt((int)lround((double)p.alt / 30.48), e->stars.altim);
    }
    if (sf < 0 || (r = nas_frec_get(e, ar->fac[sf].id, NAS_FK_STARS_ATPA, x->id)) == NULL ||
        nas_read_atparec(slice_make((const char *)r->val, r->len), &ap) != 0)
        return;
    memset(ab, 0, sizeof *ab);
    copy_str(ab->target, sizeof ab->target, ap.lead);
    t->atpa = ap.status;
    t->atpa_target = ab->target;
    t->atpa_sep = (double)ap.sep10 / 10.0;
    for (k = 0; k < ar->natpa; k++) {
        const nas_atpa_vol *v = &ar->atpa[k];
        size_t j;
        if (v->fac != sf || strcmp(v->id, ap.volume) != 0)
            continue;
        for (j = 0; j < v->ntd; j++) {
            const nas_atpa_tcp *d = &ar->atpatcp[v->td0 + j];
            const nas_tcp *tc = nas_artcc_tcp(ar, d->tcp);
            if (tc == NULL)
                continue;
            if (ab->nalert < NAS_AUTO_TCPS) {
                nas_tcp_text(tc, ab->text[ab->nalert]);
                ab->alert[ab->nalert] = ab->text[ab->nalert];
                ab->nalert++;
            }
            if (d->monitor && ab->nmonitor < NAS_AUTO_TCPS) {
                nas_tcp_text(tc, ab->text[NAS_AUTO_TCPS + ab->nmonitor]);
                ab->monitor[ab->nmonitor] = ab->text[NAS_AUTO_TCPS + ab->nmonitor];
                ab->nmonitor++;
            }
        }
        break;
    }
    t->atpa_alert = ab->alert;
    t->natpa_alert = ab->nalert;
    t->atpa_monitor = ab->monitor;
    t->natpa_monitor = ab->nmonitor;
}

/* ---- topics: line numbers and conflict alerts ------------------------------------------------- */

static void push_lines(nas *e, nas_conn *c, const nas_topic *t)
{
    size_t i, n = 0;
    buf *b;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        n += r->kind == NAS_FK_STARS_LINE && strcmp(r->fac, t->facility) == 0;
    }
    b = nas_call(c, "ReceiveStarsLineNumbers", 2);
    nas_topic_put(b, t);
    mp_array(b, (uint32_t)n);
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        nas_linerec l;
        if (r->kind != NAS_FK_STARS_LINE || strcmp(r->fac, t->facility) != 0)
            continue;
        if (nas_read_linerec(slice_make((const char *)r->val, r->len), &l) != 0)
            l.number = 0; /* unreadable: the count stays right */
        nas_put_stars_line(b, r->key, l.number);
    }
    nas_call_send(c);
}

void nas_stars_push_lines(nas *e, nas_conn *c, const nas_topic *t)
{
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner)
        return;
    push_lines(e, c, t);
}

static void push_conflicts(nas *e, nas_conn *c, const nas_topic *t)
{
    size_t i, n = 0;
    buf *b;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        n += r->kind == NAS_FK_STARS_CA && strcmp(r->fac, t->facility) == 0;
    }
    b = nas_call(c, "ReceiveStarsShortTermConflicts", 2);
    nas_topic_put(b, t);
    mp_array(b, (uint32_t)n);
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        nas_carec ca;
        if (r->kind != NAS_FK_STARS_CA || strcmp(r->fac, t->facility) != 0)
            continue;
        if (nas_read_carec(slice_make((const char *)r->val, r->len), &ca) != 0)
            memset(&ca, 0, sizeof ca);
        /* acknowledging is the display's own in this client version */
        nas_put_stars_conflict(b, r->key, ca.a, ca.b, 0);
    }
    nas_call_send(c);
}

void nas_stars_push_conflicts(nas *e, nas_conn *c, const nas_topic *t)
{
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner)
        return;
    push_conflicts(e, c, t);
}

/* One record to the subscriptions of its topic, or its removal. */
static void topic_change(nas *e, const nas_frec *r, int del, const char *category, const char *recv,
                         const char *delete_m)
{
    nas_conn *c = e->owner;
    size_t i;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE)
        return;
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, category) != 0 || strcmp(c->subs[i].facility, r->fac) != 0)
            continue;
        if (del) {
            b = nas_call(c, delete_m, 2);
            nas_topic_put(b, &c->subs[i]);
            mp_array(b, 1);
            mp_str(b, r->key);
        } else if (r->kind == NAS_FK_STARS_LINE) {
            nas_linerec l;
            if (nas_read_linerec(slice_make((const char *)r->val, r->len), &l) != 0)
                continue;
            b = nas_call(c, recv, 2);
            nas_topic_put(b, &c->subs[i]);
            mp_array(b, 1);
            nas_put_stars_line(b, r->key, l.number);
        } else {
            nas_carec ca;
            if (nas_read_carec(slice_make((const char *)r->val, r->len), &ca) != 0)
                continue;
            b = nas_call(c, recv, 2);
            nas_topic_put(b, &c->subs[i]);
            mp_array(b, 1);
            nas_put_stars_conflict(b, r->key, ca.a, ca.b, 0);
        }
        nas_call_send(c);
    }
}

void ns_auto_frec(nas *e, const nas_frec *r, int del)
{
    switch (r->kind) {
    case NAS_FK_STARS_LINE:
        topic_change(e, r, del, "StarsLineNumbers", "ReceiveStarsLineNumbers", "DeleteStarsLineNumbers");
        break;
    case NAS_FK_STARS_CA:
        topic_change(e, r, del, "StarsShortTermConflicts", "ReceiveStarsShortTermConflicts",
                     "DeleteStarsShortTermConflicts");
        break;
    case NAS_FK_STARS_COAST: coast_push(e, r, del); break;
    case NAS_FK_STARS_ATPA: {
        v2c_aircraft *a = nas_find_id(e, r->key);
        if (is_pilot(a))
            ns_push_one(e, a);
        break;
    }
    default: break;
    }
}

/* ---- the system altimeter --------------------------------------------------------------------- */

static void metar_ask(nas *e, uint64_t now)
{
    const nas_artcc *a = art(e);
    int sf = shown_sf(e);
    const char *apt;
    const nas_airport *ap;
    char station[8];
    v2_msg m;
    if (e->stars.next_metar != 0 && now < e->stars.next_metar)
        return;
    e->stars.next_metar = now + METAR_EVERY_US;
    if (sf < 0)
        return;
    apt = nas_artcc_primary_airport(a, sf, NULL);
    ap = apt[0] ? nas_navdata_airport(&e->nav, apt) : NULL;
    copy_str(station, sizeof station, ap != NULL && ap->icao[0] ? ap->icao : apt);
    if (station[0] == '\0')
        return;
    copy_str(e->stars.metar_station, sizeof e->stars.metar_station, station);
    v2_msg_init(&m, V2_MSG_METAR_REQUEST);
    m.u.metar_request.station = slice_cstr(e->stars.metar_station);
    (void)nas_send(e, &m);
}

void ns_auto_metar(nas *e, slice station, const char *text)
{
    int v;
    if (text == NULL || e->stars.metar_station[0] == '\0' || !slice_eq_cstr(station, e->stars.metar_station))
        return;
    if ((v = nas_metar_altimeter(text)) > 0)
        e->stars.altim = v;
}

/* ---- the pass ----------------------------------------------------------------------------------- */

static uint64_t next_due(nas *e)
{
    uint64_t t = e->stars.next_auto;
    size_t i;
    for (i = 0; i < e->stars.nlost; i++)
        if (e->stars.lost[i].until < t)
            t = e->stars.lost[i].until;
    return t;
}

uint64_t ns_auto_poll(nas *e, uint64_t now)
{
    if (e->stars.nlost > 0)
        lost_expire(e, now);
    if (e->stars.next_auto != 0 && now < e->stars.next_auto)
        return next_due(e);
    e->stars.next_auto = now + PASS_US;
    if (e->state != NAS_S_ONLINE || e->c == NULL || e->self == 0 || art(e) == NULL)
        return e->stars.next_auto;
    metar_ask(e, now);
    coast_recorrelate(e);
    {
        int sfs[NAS_SEC_MAX + 1];
        size_t n = my_sfs(e, sfs), i;
        at_set s;
        int gathered = 0;
        pass ps;
        ps.e = e;
        ps.budget = PASS_WRITES;
        for (i = 0; i < n; i++) {
            const nas_artcc *a = art(e);
            size_t k;
            if (ns_auto_leader(e, a->fac[sfs[i]].id) != e->self)
                continue;
            if (!gathered) {
                at_gather(e, &s);
                gathered = 1;
            }
            coast_pass(&ps, sfs[i]);
            stca_pass(&ps, sfs[i], &s);
            atpa_pass(&ps, sfs[i], &s);
            for (k = 0; k < s.n && ps.budget > 1; k++)
                sprule_one(&ps, sfs[i], &s.v[k]);
            line_pass(&ps, sfs[i], &s);
        }
        if (gathered)
            free(s.v);
    }
    coast_push_all(e);
    return next_due(e);
}

void ns_auto_reset(nas *e)
{
    e->stars.next_auto = 0;
    e->stars.next_metar = 0;
    e->stars.metar_station[0] = '\0';
    e->stars.altim = -1;
    e->stars.nca = 0;
    e->stars.nlost = 0;
}
