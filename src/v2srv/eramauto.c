/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: ERAM automation (docs/v2-server.md#facility-automation).
 *
 * For every ARTCC run here (atcauto.c: all of them on one server, the
 * lease holder's on a network of edges), each pass:
 *   - computer ids: every flight plan the ARTCC's controllers work with (one
 *     departing or arriving at an airport of the ARTCC, a target within its
 *     ERAM coverage, a track kept apart from its target, a plan a controller
 *     of the ARTCC made) gets a three-character id in the ARTCC's ten CID
 *     records, from where its callsign's search starts; an id stays its
 *     plan's while the plan exists and goes CID_HOLD_MS after the plan does,
 *     so a short gap (a pilot reconnecting, the automation moving to another
 *     edge) never renumbers a flight. NAS data kept for a plan with no
 *     aircraft (subject 0) goes with its id;
 *   - record tracks back on their targets: a coasting track (ERAM_TRK COAST)
 *     whose callsign comes back squawking the assigned code, or a track
 *     started apart from its target (QT, UNASSOC) whose target is near it
 *     with its plan active, is started on the target as its owner (who must
 *     be online) with its interim altitude, and the record goes;
 *   - coasting tracks older than the coast time go, as do a sector's route
 *     lines once the newest of them is older than the display keeps them;
 *   - conflict alert every NAS_ERAM_CA_MS: Mode C targets above the
 *     ARTCC's floor, pairs with one of them tracked by a controller of the
 *     ARTCC, predicted within 5 NM (3 NM when both are in reduced separation
 *     airspace) and 1000 ft in four minutes: one ERAM_CA record per pair
 *     ("a/b" by callsign), gone when the pair no longer conflicts. Clients
 *     draw the intruder's data block from the records.
 * And as things happen:
 *   - a tracked target that leaves the network (logs off, drops, times out)
 *     coasts: an ERAM_TRK COAST record for its owner, unless its track is
 *     frozen (au_eram_left, from the world's leave hook);
 *   - a shared track changed by a controller whose client keeps no NAS data
 *     of its own (no POSITION record: a plaintext or plain v2 controller):
 *     what the change implies goes into the target's NAS_TRACK, as a NAS
 *     client writes for its own changes: scratchpad 1 cleared, the last
 *     accepted handoff (and a forced one: a track taken without one), and
 *     the ERAM fourth line from the headings and speeds a scratchpad holds
 *     (au_track_changed).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "atc/eramgeo.h"
#include "atc/fields.h"
#include "atc/kinds.h"
#include "core/log.h"
#include "core/msgpack.h"
#include "v2srv/auto.h"

#define CID_HOLD_MS 300000u          /* a computer id outlives its plan this long */
#define CID_WRITES 10                /* the CID records (their own budget) */

static uint32_t coast_ms(const v2srv *v) { return v->cfg.eram_coast_ms ? v->cfg.eram_coast_ms : NAS_ERAM_COAST_MS; }
static uint32_t route_ms(const v2srv *v) { return v->cfg.eram_route_ms ? v->cfg.eram_route_ms : NAS_ERAM_ROUTE_MS; }
static uint32_t ca_ms(const v2srv *v) { return v->cfg.eram_ca_ms ? v->cfg.eram_ca_ms : NAS_ERAM_CA_MS; }

static int ca_floor(const nas_artcc *a)
{
    int f = nas_artcc_facility(a, a->id);
    return f >= 0 ? a->fac[f].ca_floor_ft : 0;
}

static int etrk_get(v2srv *v, const char *artcc, const char *label, nas_etrkrec *out)
{
    slice s;
    return au_rec_get(v, artcc, NAS_FK_ERAM_TRK, label, &s) && nas_read_etrkrec(s, out) == 0;
}

/* Is a target within the ARTCC's ERAM coverage? */
static int in_view(const nas_artcc *a, double lat, double lon)
{
    size_t i;
    for (i = 0; i < a->nvis; i++)
        if (nas_geo_nm(a->vis[i].lat, a->vis[i].lon, lat, lon) <= (double)AU_ERAM_VIEW_NM)
            return 1;
    return 0;
}

/* An airport of the ARTCC (by NavData; else by its internal airports). */
static int our_airport(const v2s_fmodel *md, const nas_artcc *a, const char *id)
{
    const nas_airport *ap;
    if (id[0] == '\0')
        return 0;
    ap = nas_navdata_airport(&md->nav, id);
    if (ap != NULL)
        return strcmp(ap->artcc, a->id) == 0;
    return nas_artcc_internal_airport(a, 0, id);
}

/* ---- computer ids ------------------------------------------------------------------------------ */

int au_plan_in_scope(v2s_auto *u, const nas_artcc *a, const au_plan *p)
{
    const v2s_fmodel *md = au_model(u->v);
    const au_tgt *t;
    const au_pos *pr;
    nas_etrkrec er;
    if (au_network_vfr(p))
        return 0;
    if (our_airport(md, a, p->dep) || our_airport(md, a, p->dest))
        return 1;
    if ((t = au_tgt_by_label(u, p->label)) != NULL && in_view(a, t->t.lat, t->t.lon))
        return 1;
    {
        slice s;
        if (au_rec_get(u->v, a->id, NAS_FK_PLAN_TRANSFER, p->label, &s)) {
            char id[17];
            nas_hex64(id, p->subject);
            if (slice_eq_cstr(s, id))
                return 1;
        }
    }
    if (etrk_get(u->v, a->id, p->label, &er))
        return 1; /* its track is kept apart from it */
    /* made or changed by a controller of the ARTCC */
    if ((pr = au_posrec_of(u, p->from)) != NULL && strcmp(pr->artcc, a->id) == 0)
        return 1;
    return p->from != 0 && au_posrec_of(u, p->from) == NULL && au_pos_of(u, a, p->from, 0, NULL) != NULL;
}

static au_cidhold *hold_of(v2s_auto *u, const char *artcc, const char *label, int add)
{
    size_t i;
    for (i = 0; i < u->nch; i++)
        if (strcmp(u->ch[i].label, label) == 0 && strcmp(u->ch[i].artcc, artcc) == 0)
            return &u->ch[i];
    if (!add || au_grow((void **)&u->ch, &u->capch, u->nch, sizeof *u->ch) != 0)
        return NULL;
    memset(&u->ch[u->nch], 0, sizeof u->ch[0]);
    au_cpy(u->ch[u->nch].artcc, sizeof u->ch[0].artcc, artcc);
    au_cpy(u->ch[u->nch].label, sizeof u->ch[0].label, label);
    u->ch[u->nch].since_ms = u->now;
    return &u->ch[u->nch++];
}

static void hold_drop(v2s_auto *u, au_cidhold *h) { *h = u->ch[--u->nch]; }

static void cid_pass(v2s_auto *u, const nas_artcc *a)
{
    nas_cid_table *t = calloc(1, sizeof *t);
    keys gone;
    v2s_frec_view r;
    size_t i;
    int d, budget = u->budget;
    if (t == NULL)
        return;
    for (d = 0; d < 10; d++) {
        char key[5];
        slice s;
        nas_cid_key(d, key);
        nas_cid_table_load(t, d, au_rec_get(u->v, a->id, NAS_FK_CID, key, &s) ? &s : NULL);
    }
    /* ids of plans that are gone (after the hold), and second ids of one callsign */
    memset(&gone, 0, sizeof gone);
    for (d = 0; d < 10; d++)
        for (i = 0; i < t->d[d].n;) {
            const nas_cid_ent *x = &t->d[d].e[i];
            au_cidhold *h;
            if (strcmp(nas_cid_table_find(t, x->callsign), x->cid) != 0) {
                nas_cid_table_drop(t, d, i);
                continue;
            }
            if (au_plan_by_label(u, x->callsign) != NULL) {
                if ((h = hold_of(u, a->id, x->callsign, 0)) != NULL)
                    hold_drop(u, h);
                i++;
                continue;
            }
            if ((h = hold_of(u, a->id, x->callsign, 1)) == NULL || (uint32_t)(u->now - h->since_ms) < CID_HOLD_MS) {
                i++;
                continue;
            }
            hold_drop(u, h);
            au_keys_add(&gone, x->callsign);
            nas_cid_table_drop(t, d, i);
        }
    for (i = 0; i < u->npl; i++) {
        const au_plan *p = &u->pl[i];
        if (p->label[0] && nas_cid_table_find(t, p->label)[0] == '\0' && au_plan_in_scope(u, a, p) &&
            nas_cid_table_take(t, p->label) != 0)
            log_warn("v2 automation: %s: no computer id left for %s", a->id, p->label);
    }
    u->budget = CID_WRITES;
    for (d = 0; d < 10; d++) {
        char key[5];
        buf b;
        if (!t->dirty[d])
            continue;
        nas_cid_key(d, key);
        buf_init(&b, 8192);
        nas_put_cidrec(&b, &t->d[d]);
        if (b.err || b.len > V2_FACDATA_VALUE_MAX || au_put_rec(u, a->id, NAS_FK_CID, key, 0, &b) != 0)
            log_warn("v2 automation: %s: computer ids %s were not written", a->id, key);
        buf_free(&b);
    }
    u->budget = budget;
    /* NAS data of plans without their aircraft (a DM before it came), kept while the plan was */
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++)
        if ((r.kind == NAS_FK_NAS_TRACK || r.kind == NAS_FK_PLAN_CODE) && r.subject == 0 &&
            strcmp(r.facility, a->id) == 0 && au_plan_by_label(u, r.key) == NULL &&
            hold_of(u, a->id, r.key, 0) == NULL && nas_cid_table_find(t, r.key)[0] == '\0')
            au_keys_add(&gone, r.key);
    for (i = 0; i < gone.n; i++) {
        if (au_rec_get(u->v, a->id, NAS_FK_NAS_TRACK, gone.k[i], NULL))
            au_del_rec(u, a->id, NAS_FK_NAS_TRACK, gone.k[i]);
        if (au_rec_get(u->v, a->id, NAS_FK_PLAN_CODE, gone.k[i], NULL))
            au_del_rec(u, a->id, NAS_FK_PLAN_CODE, gone.k[i]);
    }
    free(gone.k);
    free(t);
}

/* ---- record tracks --------------------------------------------------------------------------- */

/* The target is back (a coast) or near its unassociated track with its
 * plan active: the owner's track starts on it. 1 done (the record goes). */
static int associate(v2s_auto *u, const nas_artcc *a, au_tgt *t, const nas_etrkrec *r)
{
    const au_ctl *c = au_ctl_of(u, r->owner);
    if (r->mode == NAS_ETRK_COAST) {
        if (r->code > 07777u || !t->modec || t->squawk != r->code)
            return 0;
    } else if (r->mode == NAS_ETRK_UNASSOC) {
        if (t->plan == NULL || !au_plan_activated(u, a->id, t, t->plan) ||
            nas_geo_nm(r->lat, r->lon, t->t.lat, t->t.lon) > NAS_ERAM_NEAR_NM)
            return 0;
    } else {
        return 0;
    }
    if (au_owned(t) && t->k.owner != r->owner)
        return 0; /* someone else has it */
    if (c == NULL || !c->controls)
        return 0; /* its owner is away (it may resume): the record stays */
    if (!au_owned(t) && v2s_atc_as(u->v, r->owner, V2_ATC_INIT_TRACK, t->id, NULL) != 0)
        return 0;
    if (r->temp_alt > 0 && !(t->tracked && t->k.temp_alt > 0)) {
        char ft[12];
        (void)nas_dec(ft, sizeof ft, (long long)r->temp_alt * 100, 0);
        (void)v2s_atc_as(u->v, r->owner, V2_ATC_TEMP_ALT, t->id, ft);
    }
    log_info("v2 automation: %s: %s's track is on its target again (for %s)", a->id, t->label, r->owner_label);
    return 1;
}

static void etrk_pass(v2s_auto *u, const nas_artcc *a)
{
    keys gone, lines, rgone;
    v2s_frec_view r;
    size_t i, k;
    memset(&gone, 0, sizeof gone);
    memset(&lines, 0, sizeof lines);
    memset(&rgone, 0, sizeof rgone);
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++) {
        nas_etrkrec e;
        au_tgt *t;
        if (r.kind != NAS_FK_ERAM_TRK || strcmp(r.facility, a->id) != 0 || nas_read_etrkrec(r.value, &e) != 0 ||
            e.mode == NAS_ETRK_FROZEN)
            continue;
        if (e.mode == NAS_ETRK_COAST && (uint32_t)(u->now - e.start_ms) >= coast_ms(u->v)) {
            au_keys_add(&gone, r.key);
            continue;
        }
        if ((t = au_tgt_by_label(u, r.key)) != NULL && u->budget > 0 && associate(u, a, t, &e)) {
            u->budget--;
            au_keys_add(&gone, r.key);
        }
    }
    /* route lines: a sector's go once its newest is older than the display keeps it */
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++) {
        const char *slash;
        nas_erouterec *x;
        uint32_t newest = 0;
        int have = 0;
        size_t sn, j;
        v2s_frec_view g;
        if (r.kind != NAS_FK_ERAM_ROUTE || strcmp(r.facility, a->id) != 0 || (slash = strchr(r.key, '/')) == NULL)
            continue;
        sn = (size_t)(slash - r.key) + 1u;
        for (k = 0; k < lines.n && strncmp(lines.k[k], r.key, sn) != 0; k++)
            ;
        if (k < lines.n)
            continue; /* this sector's are decided */
        if ((x = malloc(sizeof *x)) == NULL)
            break;
        for (j = 0; v2s_facdata_at(u->v, j, &g) == 0; j++)
            if (g.kind == NAS_FK_ERAM_ROUTE && strcmp(g.facility, a->id) == 0 && strncmp(g.key, r.key, sn) == 0 &&
                nas_read_erouterec(g.value, x) == 0 && (!have || (int32_t)(x->added_ms - newest) > 0)) {
                newest = x->added_ms;
                have = 1;
            }
        free(x);
        au_keys_add(&lines, r.key);
        if (!have || (uint32_t)(u->now - newest) < route_ms(u->v) + NAS_ERAM_ROUTE_GRACE_MS)
            continue;
        for (j = 0; v2s_facdata_at(u->v, j, &g) == 0; j++)
            if (g.kind == NAS_FK_ERAM_ROUTE && strcmp(g.facility, a->id) == 0 && strncmp(g.key, r.key, sn) == 0)
                au_keys_add(&rgone, g.key);
    }
    free(lines.k);
    au_keys_del(u, a->id, NAS_FK_ERAM_TRK, &gone);
    au_keys_del(u, a->id, NAS_FK_ERAM_ROUTE, &rgone);
}

/* ---- conflict alert ------------------------------------------------------------------------------ */

typedef struct {
    const au_tgt *t;
    nas_eca_ac c;
    int here, reduced;
} ca_ent;

static void ca_pass(v2s_auto *u, const nas_artcc *a)
{
    int floor_ft = ca_floor(a);
    ca_ent *v = calloc(u->ntg ? u->ntg : 1u, sizeof *v);
    keys found, gone;
    v2s_frec_view r;
    size_t n = 0, i, j;
    if (v == NULL)
        return;
    memset(&found, 0, sizeof found);
    memset(&gone, 0, sizeof gone);
    for (i = 0; i < u->ntg; i++) {
        const au_tgt *t = &u->tg[i];
        ca_ent *x;
        if (!t->t.has_alt || t->t.alt_ft < floor_ft)
            continue; /* Mode C targets above the floor */
        x = &v[n++];
        x->t = t;
        x->c.lat = t->t.lat;
        x->c.lon = t->t.lon;
        x->c.alt_ft = t->t.alt_ft;
        x->c.gs_kt = t->t.gs_kt;
        x->c.trk_deg = t->t.trk_deg;
        x->c.vs_fpm = t->t.vs_fpm;
        x->c.db_alt_ft = t->tracked && t->k.temp_alt > 0 ? (int)t->k.temp_alt : (int)au_assigned_ft(t);
        x->here = au_owned(t) && au_pos_of(u, a, t->k.owner, t->id, t->k.owner_label) != NULL;
        x->reduced = nas_eram_reduced(a->asr, a->nasr, t->t.lat, t->t.lon, t->t.alt_ft);
    }
    for (i = 0; i < n; i++)
        for (j = i + 1u; j < n; j++) {
            const ca_ent *p = &v[i], *q = &v[j];
            const au_tgt *lo = strcmp(p->t->label, q->t->label) < 0 ? p->t : q->t, *hi = lo == p->t ? q->t : p->t;
            char key[65];
            slice old;
            nas_carec cr;
            buf b;
            if (!p->here && !q->here)
                continue; /* one of them is this ARTCC's */
            if (nas_geo_nm(p->c.lat, p->c.lon, q->c.lat, q->c.lon) > NAS_ERAM_CA_PAIR_NM ||
                !nas_eca_conflict(&p->c, &q->c, p->reduced && q->reduced ? NAS_ECA_REDUCED_NM : NAS_ECA_LATERAL_NM,
                                  NAS_ECA_LOOKAHEAD_S))
                continue;
            nas_cat(key, sizeof key, lo->label, "/", hi->label, (const char *)NULL);
            au_keys_add(&found, key);
            if (au_rec_get(u->v, a->id, NAS_FK_ERAM_CA, key, &old) && nas_read_carec(old, &cr) == 0)
                continue; /* already up */
            memset(&cr, 0, sizeof cr);
            au_cpy(cr.a, sizeof cr.a, lo->label);
            au_cpy(cr.b, sizeof cr.b, hi->label);
            cr.since_ms = u->now;
            buf_init(&b, 128);
            nas_put_carec(&b, &cr);
            if (au_put_rec(u, a->id, NAS_FK_ERAM_CA, key, lo->id, &b) == 0)
                log_info("v2 automation: %s: conflict alert %s / %s", a->id, lo->label, hi->label);
            buf_free(&b);
        }
    /* pairs no longer in conflict, or gone */
    for (i = 0; v2s_facdata_at(u->v, i, &r) == 0; i++) {
        size_t k;
        if (r.kind != NAS_FK_ERAM_CA || strcmp(r.facility, a->id) != 0)
            continue;
        for (k = 0; k < found.n && strcmp(found.k[k], r.key) != 0; k++)
            ;
        if (k == found.n)
            au_keys_add(&gone, r.key);
    }
    au_keys_del(u, a->id, NAS_FK_ERAM_CA, &gone);
    free(found.k);
    free(v);
}

/* ---- the codes plans hold -------------------------------------------------------------------- */

static int plancode_get(v2srv *v, const char *artcc, const char *label, nas_plancoderec *out)
{
    slice s;
    return au_rec_get(v, artcc, NAS_FK_PLAN_CODE, label, &s) && nas_read_plancoderec(s, out) == 0;
}

static int plancode_put(v2s_auto *u, const char *artcc, const char *label, uint16_t code, uint64_t by,
                        const char *by_label)
{
    nas_plancoderec r;
    buf b;
    int rc;
    if (plancode_get(u->v, artcc, label, &r) && r.code == code && r.by == by)
        return 0;
    memset(&r, 0, sizeof r);
    r.code = code;
    r.by = by;
    au_cpy(r.by_label, sizeof r.by_label, by_label ? by_label : "");
    r.at_ms = u->now;
    buf_init(&b, 64);
    nas_put_plancoderec(&b, &r);
    rc = au_put_rec(u, artcc, NAS_FK_PLAN_CODE, label, 0, &b);
    buf_free(&b);
    return rc;
}

uint16_t v2s_auto_codes_held(v2srv *v, const char *label, unsigned char used[4096 / 8])
{
    v2s_frec_view r;
    uint16_t current = V2_CODE_NONE;
    size_t i;
    memset(used, 0, 4096 / 8);
    for (i = 0; v2s_facdata_at(v, i, &r) == 0; i++) {
        nas_plancoderec c;
        if (r.kind != NAS_FK_PLAN_CODE || nas_read_plancoderec(r.value, &c) != 0 || c.code > 07777u)
            continue;
        if (label != NULL && strcmp(r.key, label) == 0)
            current = c.code;
        else
            used[c.code >> 3] = (unsigned char)(used[c.code >> 3] | (1u << (c.code & 7u)));
    }
    return current;
}

static int same_apt(void *ud, const char *x, const char *y) { return au_same_airport((const v2s_fmodel *)ud, x, y); }

/* Does a plan originate in the ARTCC (departs one of its airports, or one of
 * its controllers made it)? */
static int originates(v2s_auto *u, const nas_artcc *a, const au_plan *p)
{
    const au_pos *pr;
    if (our_airport(au_model(u->v), a, p->dep))
        return 1;
    if ((pr = au_posrec_of(u, p->from)) != NULL)
        return strcmp(pr->artcc, a->id) == 0;
    return p->from != 0 && au_pos_of(u, a, p->from, 0, NULL) != NULL;
}

/* Every plan's code lives with it: a code its track was given is kept for
 * it; a pilot back (or come) with its plan gets its code again; a plan for
 * an aircraft not connected that originates in the ARTCC gets a code from
 * the ARTCC's banks (internal when it stays in the ARTCC). */
static void code_pass(v2s_auto *u, const nas_artcc *a)
{
    const v2s_fmodel *md = au_model(u->v);
    size_t i;
    for (i = 0; i < u->npl; i++) {
        const au_plan *p = &u->pl[i];
        au_tgt *t = au_tgt_by_label(u, p->label);
        nas_plancoderec pc;
        int have = plancode_get(u->v, a->id, p->label, &pc);
        if (au_network_vfr(p) || u->budget <= 0)
            continue;
        if (t != NULL && t->id == p->subject) {
            /* connected with this plan */
            if (t->tracked && t->k.beacon <= 07777u) {
                if (have || au_plan_in_scope(u, a, p)) {
                    const au_ctl *c = au_ctl_of(u, t->k.beacon_by);
                    (void)plancode_put(u, a->id, p->label, t->k.beacon, t->k.beacon_by, c ? c->callsign : "");
                }
            } else if (have && pc.code <= 07777u && (!t->tracked || t->k.beacon > 07777u)) {
                if (v2s_track_set_beacon(u->v, t->id, pc.code, pc.by) == 0) {
                    u->budget--;
                    log_info("v2 automation: %s: %s has its plan's code %04o again", a->id, p->label, pc.code);
                }
            }
            continue;
        }
        if (have || v2s_aplan_label(u->v, p->subject) == NULL || !originates(u, a, p))
            continue;
        {
            nas_code_range r[V2_MAX_CODE_RANGES];
            v2_code_range q[V2_MAX_CODE_RANGES];
            const au_ctl *c;
            size_t n, k;
            uint16_t code;
            n = nas_artcc_code_ranges(a, nas_artcc_internal_dest(a, p->dest, same_apt, (void *)(uintptr_t)md), r,
                                      V2_MAX_CODE_RANGES);
            if (n == 0) { /* no bank for it in the data: a general range */
                r[0].first = 00101;
                r[0].last = 07677;
                n = 1;
            }
            for (k = 0; k < n; k++) {
                q[k].first = r[k].first;
                q[k].last = r[k].last;
            }
            code = v2s_code_pick(u->v, q, n, p->subject, V2_CODE_NONE);
            if (code == V2_CODE_NONE) {
                log_warn("v2 automation: %s: no code left for %s", a->id, p->label);
                continue;
            }
            /* assigned as the controller who made the plan, while online:
             * the pilot gets it from them when it connects */
            c = au_ctl_of(u, p->from);
            if (plancode_put(u, a->id, p->label, code, c ? p->from : 0, c ? c->callsign : "") == 0)
                log_info("v2 automation: %s: %s (not connected) is given code %04o", a->id, p->label, code);
        }
    }
}

/* The requester's ARTCC, or an existing reservation for an unmapped
 * controller. A lease conflict tells us which edge to ask. */
const char *v2s_auto_code_artcc(v2srv *v, uint64_t by, const char *label, uint16_t *holder)
{
    v2s_auto *u = au_of(v);
    const v2s_fmodel *md = au_model(v);
    const au_ctl *c;
    const char *artcc = NULL;
    const au_lease *l;
    size_t i;
    *holder = 0;
    if (u == NULL || md == NULL)
        return NULL;
    au_gather_ctls(u);
    au_gather_pos(u);
    c = au_ctl_of(u, by);
    for (i = 0; i < md->nartcc; i++) {
        const nas_artcc *a = &md->artcc[i];
        if (au_pos_of(u, a, by, 0, c ? c->callsign : NULL) != NULL) {
            artcc = a->id;
            break;
        }
        if (artcc == NULL && au_rec_get(v, a->id, NAS_FK_PLAN_CODE, label, NULL))
            artcc = a->id;
    }
    if (artcc != NULL && !au_runs_artcc(u, artcc) && (l = au_lease_of(u, artcc)) != NULL)
        *holder = l->holder;
    return artcc;
}

int v2s_auto_plan_code(v2srv *v, const char *artcc, uint64_t by, const char *callsign, const char *label,
                       uint16_t code)
{
    v2s_auto *u = au_of(v);
    int budget, rc;
    if (u == NULL || au_model(v) == NULL || v2s_fac_artcc(au_model(v), artcc) == NULL || !au_runs_artcc(u, artcc))
        return -1;
    u->now = v2s_now_ms(v);
    budget = u->budget;
    u->budget = 1;
    rc = plancode_put(u, artcc, label, code, by, callsign);
    u->budget = budget;
    return rc;
}

/* ---- the ARTCC's pass ------------------------------------------------------------------------------ */

/* A late observer must see the same reached-altitude indication even
 * after the flight has left that level. The record follows its session. */
static void level_pass(v2s_auto *u, const nas_artcc *a)
{
    size_t i;
    for (i = 0; i < u->ntg && u->budget > 0; i++) {
        const au_tgt *t = &u->tg[i];
        uint32_t assigned = au_assigned_ft(t), level;
        uint64_t previous = 0, writer;
        slice value;
        int have = v2s_facdata_peek(u->v, a->id, NAS_FK_ERAM_LEVEL, t->tid, &writer, &value) == 0;
        if (have && !writer) {
            mp_reader rd;
            mp_reader_init(&rd, value.p, value.n);
            if (mp_read_u64(&rd, &previous) || previous > UINT32_MAX || !mp_at_end(&rd))
                previous = 0;
        }
        level = nas_eram_level((uint32_t)previous, assigned, t->t.has_alt, t->t.alt_ft);
        if (level == 0) {
            if (have)
                au_del_rec(u, a->id, NAS_FK_ERAM_LEVEL, t->tid);
        } else if (level != previous &&
                   (in_view(a, t->t.lat, t->t.lon) || (t->plan && au_plan_in_scope(u, a, t->plan)) ||
                    (au_owned(t) && au_pos_of(u, a, t->k.owner, t->id, t->k.owner_label)))) {
            buf b;
            buf_init(&b, 16);
            mp_uint(&b, level);
            (void)au_put_rec(u, a->id, NAS_FK_ERAM_LEVEL, t->tid, t->id, &b);
            buf_free(&b);
        }
    }
}

void au_eram_run(v2s_auto *u, const nas_artcc *a)
{
    au_lease *l = au_lease_of(u, a->id);
    long long wall = v2s_wall_ms(u->v);
    cid_pass(u, a);
    code_pass(u, a);
    etrk_pass(u, a);
    level_pass(u, a);
    if (l != NULL && wall >= l->next_ca_ms) {
        ca_pass(u, a);
        l->next_ca_ms = wall + (long long)ca_ms(u->v);
    }
}

/* ---- a tracked target left ------------------------------------------------------------------------- */

void au_eram_left(v2s_auto *u, const nas_artcc *a, uint64_t session, const char *label, const v2_motion *m,
                  const v2s_track_info *k)
{
    const nas_pos *p = au_pos_of(u, a, k->owner, session, k->owner_label);
    nas_etrkrec r;
    v2_pose ps;
    double gs, trk;
    buf b;
    if (p == NULL || !p->has_eram || label[0] == '\0' || etrk_get(u->v, a->id, label, &r))
        return; /* not an ERAM sector's, or frozen (or already apart) */
    v2_model(m, u->now, &ps);
    memset(&r, 0, sizeof r);
    r.mode = NAS_ETRK_COAST;
    au_cpy(r.aid, sizeof r.aid, label);
    r.lat = au_lat_deg(ps.lat);
    r.lon = au_lon_deg(ps.lon);
    r.temp_alt = k->temp_alt > 0 ? (int16_t)((k->temp_alt + 50u) / 100u) : (int16_t)-1;
    r.code = k->beacon;
    au_cpy(r.voice, sizeof r.voice, k->voice);
    if (m->disc.xpdr_mode != V2_XPDR_STANDBY) {
        r.has_alt = 1;
        r.alt_ft = (int32_t)lround((double)ps.alt / AU_CM_PER_FT / 100.0) * 100;
    }
    gs = sqrt((double)ps.vn * (double)ps.vn + (double)ps.ve * (double)ps.ve) / AU_CMS_PER_KT;
    trk = gs >= 1.0 ? atan2((double)ps.ve, (double)ps.vn) * (180.0 / AU_PI) : 0.0;
    r.gs_kt = (uint16_t)(gs < 5000.0 ? lround(gs) : 0);
    r.trk_deg = trk < 0.0 ? trk + 360.0 : trk;
    r.start_ms = u->now ? u->now : 1u;
    r.owner = k->owner;
    au_cpy(r.owner_label, sizeof r.owner_label, k->owner_label);
    buf_init(&b, 256);
    nas_put_etrkrec(&b, &r);
    if (!b.err && v2s_facdata_server_put_s(u->v, a->id, NAS_FK_ERAM_TRK, label, r.owner, slice_make(b.p, b.len)) == 0)
        log_info("v2 automation: %s: %s coasts (its target left)", a->id, label);
    buf_free(&b);
}

/* ---- what a track change implies -------------------------------------------------------------------- */

/* A scratchpad set by a controller with no NAS data of its own: the ERAM
 * fourth line takes in what it holds (headings and speeds in their common
 * forms; cleared, the item it held). 1 if r changed. */
static int absorb(nas_trackrec *r, const char *before, const char *after)
{
    nas_eram_hsf h;
    int changed = 0;
    au_cpy(h.heading, sizeof h.heading, r->heading);
    au_cpy(h.speed, sizeof h.speed, r->speed);
    au_cpy(h.text, sizeof h.text, r->text);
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
        au_cpy(r->heading, sizeof r->heading, h.heading);
        au_cpy(r->speed, sizeof r->speed, h.speed);
        au_cpy(r->text, sizeof r->text, h.text);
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

/* The STARS TCP that handed a track off owned it before (prev_owned). */
static void stars_prev_owned(v2s_auto *u, const nas_artcc *a, uint64_t target, uint64_t from, const char *from_label)
{
    int ti = au_tcp_of(a, au_pos_of(u, a, from, target, from_label));
    char tid[17], key[65];
    nas_stars_shared st;
    nas_rec_tail tail;
    slice old;
    buf b;
    if (ti < 0 || a->tcp[ti].fac < 0)
        return;
    nas_hex64(tid, target);
    nas_cat(key, sizeof key, a->tcp[ti].id, "/", tid, (const char *)NULL);
    if (!au_rec_get(u->v, a->fac[a->tcp[ti].fac].id, NAS_FK_STARS_TCP, key, &old) ||
        nas_read_tcprec(old, &st, &tail) != 0) {
        memset(&st, 0, sizeof st);
        memset(&tail, 0, sizeof tail);
        au_cpy(st.tcp_id, sizeof st.tcp_id, a->tcp[ti].id);
        st.leader = 5;
    }
    if (st.prev_owned)
        return;
    st.prev_owned = 1;
    buf_init(&b, 256);
    nas_put_tcprec(&b, &st, &tail);
    if (!b.err)
        (void)v2s_facdata_server_put_s(u->v, a->fac[a->tcp[ti].fac].id, NAS_FK_STARS_TCP, key, target,
                                       slice_make(b.p, b.len));
    buf_free(&b);
}

void au_track_changed(v2s_auto *u, uint64_t target, uint64_t writer, const v2s_track_info *before,
                      const v2s_track_info *after)
{
    const v2s_fmodel *md = au_model(u->v);
    char label[V2_LABEL_MAX + 1];
    size_t i;
    int accepted, taken, mine;
    if (md == NULL)
        return;
    au_gather_pos(u);
    au_gather_ctls(u);
    v2s_label_of(u->v, target, label, sizeof label);
    u->now = v2s_now_ms(u->v);
    accepted = before->owner != 0 && after->owner != 0 && after->owner != before->owner &&
               before->handoff_to == after->owner;
    taken = before->owner != 0 && after->owner != 0 && after->owner != before->owner && !accepted;
    /* a NAS client writes what its own changes imply; the server, for everyone else's */
    mine = writer != 0 && au_posrec_of(u, writer) == NULL;
    for (i = 0; i < md->nartcc; i++) {
        const nas_artcc *a = &md->artcc[i];
        const nas_pos *pw, *p1, *p2;
        nas_trackrec r;
        int change = 0, budget = u->budget;
        if (!au_runs_artcc(u, a->id))
            continue;
        /* the handing-off TCP owned it before (its own display keeps that, if it has one) */
        if (accepted && au_posrec_of(u, before->owner) == NULL)
            stars_prev_owned(u, a, target, before->owner, before->owner_label);
        if (!mine || label[0] == '\0')
            continue;
        pw = au_pos_of(u, a, writer, target, NULL);
        p1 = before->owner ? au_pos_of(u, a, before->owner, target, before->owner_label) : NULL;
        p2 = after->owner ? au_pos_of(u, a, after->owner, target, after->owner_label) : NULL;
        if (pw == NULL && p1 == NULL && p2 == NULL)
            continue; /* nobody of this ARTCC */
        (void)au_trk_get(u->v, a->id, label, &r);
        /* scratchpad 1 (as STARS shows it) was cleared */
        if (nas_sp1_visible(before->sp, &r)[0] && !nas_sp1_visible(after->sp, &r)[0] && !r.sp1_cleared) {
            r.sp1_cleared = 1;
            change = 1;
        }
        if (accepted || (taken && (p1 == NULL || p1 != p2))) {
            /* a handoff accepted; or taken without one (a /OK take, IT on a
             * track someone has) from another position: ERAM's forced handoff */
            r.ho_from = before->owner;
            r.ho_to = after->owner;
            r.ho_at_ms = u->now;
            r.ho_forced = (uint8_t)!accepted;
            change = 1;
        }
        if (strcmp(before->sp, after->sp) != 0)
            change |= absorb(&r, before->sp, after->sp);
        if (!change)
            continue;
        u->budget = 1;
        (void)au_trk_put(u, a->id, label, target, &r);
        u->budget = budget;
    }
}
