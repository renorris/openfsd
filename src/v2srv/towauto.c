/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* v2 server: surface automation (docs/v2-server.md#facility-automation).
 *
 * For every ASDE-X and SAID facility of an ARTCC run here, each pass:
 *   - coasted and dropped tracks: a surface track whose target goes away
 *     (leaves the network, or the coverage other than by climbing out of it)
 *     becomes an ASDEX_COAST (SAID_COAST) record with the lowest free
 *     three-digit id, dropped when its flight plan's destination is the
 *     facility's airport; the record goes after the coast time, or when the
 *     target is back (the same session tracked again, or a target of the
 *     same aircraft id whose code matches its plan);
 *   - suspended tracks: suspended for the suspend time ends the track (the
 *     target is unknown until tagged); two suspended tracks given one letter
 *     (two controllers at once) are told apart;
 *   - the arrival alert inhibits of the safety logic configuration that are
 *     older than the inhibit time go;
 *   - safety logic (ASDE-X): an ASDEX_ALERT record per alert, cleared after
 *     NAS_SL_CLEAR_PASSES passes without it, and the active hold bars
 *     (ASDEX_HOLD), from the facility's surface geometry (fac.h: its
 *     SafetyLogic file, else NavData's runways), the runway configuration
 *     and closed runways its controllers set (ASDEX_SAFETY).
 * The data block a coast record keeps is what the facility's displays
 * showed: the controllers' changes (ASDEX_ANNOT), the plan's category,
 * type and paired fix, the shared track's scratchpads and code.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "atc/fields.h"
#include "atc/kinds.h"
#include "atc/towrec.h"
#include "core/log.h"
#include "v2srv/auto.h"

#define TOWER_WRITES 12
#define MAX_ALERTS 64

enum { SYS_ASDEX, SYS_SAID };

static uint32_t coast_ms(const v2srv *v) { return v->cfg.asdex_coast_ms ? v->cfg.asdex_coast_ms : NAS_ASDEX_COAST_MS; }
static uint32_t suspend_ms(const v2srv *v)
{
    return v->cfg.asdex_suspend_ms ? v->cfg.asdex_suspend_ms : NAS_ASDEX_SUSPEND_MS;
}
static uint32_t inhibit_ms(const v2srv *v)
{
    return v->cfg.asdex_inhibit_ms ? v->cfg.asdex_inhibit_ms : NAS_ASDEX_INHIBIT_MS;
}

static uint8_t coast_kind(int sys) { return sys == SYS_SAID ? NAS_FK_SAID_COAST : NAS_FK_ASDEX_COAST; }
static uint8_t annot_kind(int sys) { return sys == SYS_SAID ? NAS_FK_SAID_ANNOT : NAS_FK_ASDEX_ANNOT; }

typedef struct {
    v2s_auto *u;
    const nas_artcc *a;
    int fi;
    const nas_fac *f;
    int sys;
    nas_geo g;                  /* the display's centre */
} fctx;

static double nm(nas_geo g, double lat, double lon) { return nas_geo_nm(g.lat, g.lon, lat, lon); }

/* Within the display's coverage? */
static int covered(const fctx *c, const au_tgt *t)
{
    if (c->sys == SYS_SAID) /* no primary targets: transponders only */
        return t->modec && nm(c->g, t->t.lat, t->t.lon) <= NAS_SAID_RANGE_NM;
    return nm(c->g, t->t.lat, t->t.lon) <= (double)c->f->asdex_range_nm &&
           (t->ground || (double)t->alt_cm / AU_CM_PER_FT <= (double)c->f->asdex_ceiling_ft);
}

/* Left the coverage by climbing out of it? */
static int climbed_out(const fctx *c, const au_tgt *t)
{
    if (c->sys == SYS_SAID || t->ground)
        return 0;
    return nm(c->g, t->t.lat, t->t.lon) <= (double)c->f->asdex_range_nm &&
           (double)t->alt_cm / AU_CM_PER_FT > (double)c->f->asdex_ceiling_ft;
}

static void annot_of(const fctx *c, uint64_t target, nas_tower_annot *out)
{
    char key[17];
    slice s;
    nas_hex64(key, target);
    if (!au_rec_get(c->u->v, c->f->id, annot_kind(c->sys), key, &s) || nas_read_tower_annot(s, out) != 0)
        nas_tower_annot_init(out);
}

/* Does a surface track exist (ASDE-X: transponder on or tagged; SAID: always)? */
static int has_track(const nas_tower_annot *an, const fctx *c, const au_tgt *t)
{
    if (an->terminated)
        return 0;
    return c->sys == SYS_SAID || t->modec || an->tagged;
}

/* The track's code is its plan's (the target squawks what it was assigned). */
static int correlates(const au_tgt *t)
{
    return t->plan != NULL && t->tracked && t->k.beacon <= 07777u && t->modec && t->squawk == t->k.beacon;
}

/* The flight's voice capability (its track's, else its plan's remarks). */
static int voice_of(const au_tgt *t)
{
    const char *v = t->tracked ? t->k.voice : "";
    const char *r;
    if (v[0] == 'v' || v[0] == 'V')
        return 1;
    if (v[0] == 'r' || v[0] == 'R')
        return 2;
    if (v[0] == 't' || v[0] == 'T')
        return 3;
    for (r = t->plan && t->plan->remarks ? t->plan->remarks : ""; r[0] && r[1] && r[2]; r++)
        if (r[0] == '/' && r[2] == '/') {
            char ch = r[1];
            if (ch == 'V' || ch == 'v')
                return 1;
            if (ch == 'R' || ch == 'r')
                return 2;
            if (ch == 'T' || ch == 't')
                return 3;
        }
    return 0;
}

/* Is the facility's wake data CWT (its STARS adaptation, or the one above, has RECAT)? */
static int cwt_facility(const nas_artcc *a, int fi)
{
    int sf;
    if (a->fac[fi].recat)
        return 1;
    sf = nas_artcc_stars_facility(a, fi);
    if (sf >= 0 && a->fac[sf].recat)
        return 1;
    return a->fac[fi].parent >= 0 && a->fac[a->fac[fi].parent].recat;
}

/* Is dest the facility's airport? */
static int dest_here(const v2s_fmodel *md, const nas_fac *f, const char *dest)
{
    const nas_airport *ap;
    if (dest == NULL || dest[0] == '\0')
        return 0;
    if (strcmp(dest, f->id) == 0)
        return 1;
    ap = nas_navdata_airport(&md->nav, f->id);
    return ap != NULL && (strcmp(dest, ap->faa) == 0 || strcmp(dest, ap->icao) == 0);
}

/* The data block the facility's displays show a target with (0: no track
 * there; *silent: no coast either, it climbed out or its track ended). */
static int snap(const fctx *c, const au_tgt *t, nas_sl_coast *out, int *silent)
{
    const v2s_fmodel *md = au_model(c->u->v);
    nas_tower_annot an;
    nas_equip q;
    int corr, vfr = 0, dest_fix;
    const char *eq, *route = "", *dest = "";
    char faa[4] = "";
    nas_trackrec tr;
    memset(out, 0, sizeof *out);
    *silent = 0;
    if (!covered(c, t)) {
        *silent = climbed_out(c, t);
        return 0;
    }
    annot_of(c, t->id, &an);
    if (!has_track(&an, c, t)) {
        *silent = 1;
        return 0;
    }
    corr = correlates(t);
    if (t->plan != NULL) {
        const nas_airport *ap;
        eq = t->plan->aircraft;
        route = t->plan->route ? t->plan->route : "";
        dest = t->plan->dest;
        vfr = t->plan->rules[0] == 'V' || t->plan->rules[0] == 'v';
        if (dest[0] && (ap = nas_navdata_airport(&md->nav, dest)) != NULL && strlen(ap->faa) == 3)
            au_cpy(faa, sizeof faa, ap->faa);
    } else {
        eq = t->aircraft;
    }
    nas_equip_parse(eq, &q);
    out->target = t->id;
    au_cpy(out->aircraft_id, sizeof out->aircraft_id, t->label);
    au_cpy(out->callsign, sizeof out->callsign, (corr || an.tagged) && !an.blanked ? t->label : "");
    if (an.ov_cat)
        au_cpy(out->cat, sizeof out->cat, an.cat);
    else
        nas_asdex_category(cwt_facility(c->a, c->fi), nas_acdata_find(&md->ac, q.type), q.wake, q.type, vfr, out->cat);
    au_cpy(out->type, sizeof out->type, an.ov_type ? an.type : q.type);
    dest_fix = c->sys == SYS_SAID ? c->f->said_dest_fix : c->f->asdex_dest_fix;
    if (an.ov_fix)
        au_cpy(out->fix, sizeof out->fix, an.fix);
    else
        nas_asdex_fix(c->a, c->fi, c->sys == SYS_SAID, route, faa, dest_fix, out->fix);
    if (t->tracked) {
        (void)au_trk_get(c->u->v, c->a->id, t->label, &tr);
        au_cpy(out->sp1, sizeof out->sp1, nas_sp1_visible(t->k.sp, &tr));
        au_cpy(out->sp2, sizeof out->sp2, t->k.sp2);
    }
    out->voice = voice_of(t);
    if (an.ov_beacon) {
        out->has_beacon = an.beacon >= 0;
        out->beacon = an.beacon;
    } else {
        /* SAID: a code that matches no flight plan is unidentified */
        out->has_beacon = t->modec && (c->sys == SYS_ASDEX || corr || an.tagged);
        out->beacon = nas_code_decimal(t->squawk);
    }
    out->has_alt = t->modec;
    out->alt_ft = (double)t->alt_cm / AU_CM_PER_FT;
    out->has_fp = t->plan != NULL;
    out->dropped = (uint8_t)(t->plan != NULL && dest_here(md, c->f, t->plan->dest));
    out->lat = t->t.lat;
    out->lon = t->t.lon;
    out->hdg = t->hdg;
    return 1;
}

/* ---- what the facility had ---------------------------------------------------------------- */

static au_surf *surf_find(v2s_auto *u, const char *fac, int sys, uint64_t session)
{
    size_t i;
    for (i = 0; i < u->nsf; i++)
        if (u->sf[i].session == session && u->sf[i].sys == sys && strcmp(u->sf[i].fac, fac) == 0)
            return &u->sf[i];
    return NULL;
}

static au_surf *surf_add(v2s_auto *u, const char *fac, int sys, uint64_t session)
{
    au_surf *t;
    if (au_grow((void **)&u->sf, &u->capsf, u->nsf, sizeof *u->sf) != 0)
        return NULL;
    t = &u->sf[u->nsf++];
    memset(t, 0, sizeof *t);
    au_cpy(t->fac, sizeof t->fac, fac);
    t->sys = sys;
    t->session = session;
    return t;
}

static void surf_drop(v2s_auto *u, size_t i) { u->sf[i] = u->sf[--u->nsf]; }

/* ---- coasted and dropped tracks -------------------------------------------------------------- */

static int coast_used(void *ud, const char *id)
{
    const fctx *c = ud;
    v2s_frec_view r;
    size_t i;
    for (i = 0; v2s_facdata_at(c->u->v, i, &r) == 0; i++) {
        nas_sl_coast x;
        if (r.kind == coast_kind(c->sys) && strcmp(r.facility, c->f->id) == 0 && nas_read_sl_coast(r.value, &x) == 0 &&
            strcmp(x.coast_id, id) == 0)
            return 1;
    }
    return 0;
}

static void coast_new(fctx *c)
{
    v2s_auto *u = c->u;
    size_t i;
    for (i = 0; i < u->nsf; i++)
        if (u->sf[i].sys == c->sys && strcmp(u->sf[i].fac, c->f->id) == 0)
            u->sf[i].seen = 0;
    for (i = 0; i < u->ntg; i++) {
        const au_tgt *t = &u->tg[i];
        au_surf *s = surf_find(u, c->f->id, c->sys, t->id);
        nas_sl_coast sn;
        int silent = 0;
        if (snap(c, t, &sn, &silent)) {
            if (s == NULL && (s = surf_add(u, c->f->id, c->sys, t->id)) == NULL)
                return;
            au_cpy(s->id, sizeof s->id, t->tid);
            s->snap = sn;
            s->seen = 1;
            s->departed = 0;
        } else if (s != NULL) {
            s->seen = 0;
            s->departed = (uint8_t)silent;
            if (silent)
                s->id[0] = '\0'; /* nothing to coast */
        }
    }
    for (i = 0; i < u->nsf;) {
        au_surf *s = &u->sf[i];
        nas_sl_coast x;
        slice old;
        buf b;
        if (s->sys != c->sys || strcmp(s->fac, c->f->id) != 0 || s->seen) {
            i++;
            continue;
        }
        if (s->departed || s->id[0] == '\0' || au_rec_get(u->v, c->f->id, coast_kind(c->sys), s->id, &old)) {
            surf_drop(u, i);
            continue;
        }
        x = s->snap;
        nas_sl_coast_id(coast_used, c, x.coast_id);
        x.until_ms = u->now + coast_ms(u->v);
        buf_init(&b, 512);
        nas_put_sl_coast(&b, &x);
        if (x.coast_id[0] == '\0' || au_put_rec(u, c->f->id, coast_kind(c->sys), s->id, 0, &b) == 0) {
            if (x.coast_id[0])
                log_info("v2 automation: %s %s: %s %s (%s)", c->f->id, c->sys == SYS_SAID ? "SAID" : "ASDE-X",
                         x.aircraft_id[0] ? x.aircraft_id : s->id, x.dropped ? "dropped" : "coasts", x.coast_id);
            surf_drop(u, i);
        } else {
            i++; /* no writes left this pass */
        }
        buf_free(&b);
    }
}

/* Coast records that are over: timed out, or their target is back. */
static void coast_end(fctx *c)
{
    v2s_auto *u = c->u;
    keys ks, gone;
    size_t i, k;
    au_keys_of(u, c->f->id, coast_kind(c->sys), &ks);
    memset(&gone, 0, sizeof gone);
    for (i = 0; i < ks.n; i++) {
        nas_sl_coast x;
        slice s;
        int back = 0;
        if (!au_rec_get(u->v, c->f->id, coast_kind(c->sys), ks.k[i], &s))
            continue;
        if (nas_read_sl_coast(s, &x) != 0 || (int32_t)(u->now - x.until_ms) >= 0) {
            au_keys_add(&gone, ks.k[i]);
            continue;
        }
        for (k = 0; k < u->ntg && !back; k++) {
            const au_tgt *t = &u->tg[k];
            nas_sl_coast sn;
            int silent;
            if (t->id != x.target && strcmp(t->label, x.aircraft_id) != 0)
                continue;
            if (!snap(c, t, &sn, &silent))
                continue;
            /* the same target, or one with its aircraft id squawking its plan's code */
            if (t->id == x.target || sn.callsign[0] != '\0')
                back = 1;
        }
        if (back)
            au_keys_add(&gone, ks.k[i]);
    }
    au_keys_del(u, c->f->id, coast_kind(c->sys), &gone);
    free(ks.k);
}

/* Suspended tracks: the suspend time ends them; letters stay unique. */
static void suspend_pass(fctx *c)
{
    v2s_auto *u = c->u;
    keys ks;
    nas_sl_susp *t;
    size_t *at, i, n = 0;
    au_keys_of(u, c->f->id, annot_kind(c->sys), &ks);
    t = ks.n ? calloc(ks.n, sizeof *t) : NULL;
    at = ks.n ? calloc(ks.n, sizeof *at) : NULL;
    for (i = 0; t != NULL && at != NULL && i < ks.n; i++) {
        nas_tower_annot an;
        slice s;
        if (!au_rec_get(u->v, c->f->id, annot_kind(c->sys), ks.k[i], &s) || nas_read_tower_annot(s, &an) != 0 ||
            !an.suspended)
            continue;
        memcpy(t[n].letter, an.coast_id, sizeof t[n].letter);
        t[n].letter[3] = '\0';
        t[n].since_ms = an.suspended_ms;
        at[n++] = i;
    }
    if (n > 0 && nas_sl_suspend_pass(t, n, u->now, suspend_ms(u->v)) > 0) {
        for (i = 0; i < n; i++) {
            nas_tower_annot an;
            v2s_frec_view r;
            slice s;
            buf b;
            uint64_t subject = 0;
            size_t j;
            if ((!t[i].expired && !t[i].changed) || !au_rec_get(u->v, c->f->id, annot_kind(c->sys), ks.k[at[i]], &s) ||
                nas_read_tower_annot(s, &an) != 0)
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
            for (j = 0; v2s_facdata_at(u->v, j, &r) == 0; j++)
                if (r.kind == annot_kind(c->sys) && strcmp(r.facility, c->f->id) == 0 &&
                    strcmp(r.key, ks.k[at[i]]) == 0) {
                    subject = r.subject;
                    break;
                }
            buf_init(&b, 256);
            nas_put_tower_annot(&b, &an);
            (void)au_put_rec(u, c->f->id, annot_kind(c->sys), ks.k[at[i]], subject, &b);
            buf_free(&b);
        }
    }
    free(t);
    free(at);
    free(ks.k);
}

/* ---- safety logic ---------------------------------------------------------------------------- */

static void state_of(v2s_auto *u, const char *fac, nas_sl_state *out)
{
    slice s;
    if (!au_rec_get(u->v, fac, NAS_FK_ASDEX_SAFETY, "", &s) || nas_read_sl_state(s, u->now, out) != 0)
        nas_sl_state_init(out);
}

static int has_mil(const char *sp) { return sp != NULL && strstr(sp, "MIL") != NULL; }

static int sl_target(const fctx *c, const au_tgt *t, nas_sl_target *x, char label[16])
{
    nas_tower_annot an;
    memset(x, 0, sizeof *x);
    label[0] = '\0';
    if (!covered(c, t))
        return -1;
    annot_of(c, t->id, &an);
    x->aid = t->label;
    x->lat = t->t.lat;
    x->lon = t->t.lon;
    x->alt_ft = (double)t->alt_cm / AU_CM_PER_FT;
    x->on_ground = t->ground;
    x->gs_kt = floor(t->t.gs_kt + 0.5);
    x->trk_deg = t->t.trk_deg;
    x->vs_fpm = (double)t->t.vs_fpm;
    x->landed = t->ground && t->air_ms != 0 && (int32_t)(c->u->now - t->air_ms) <= (int32_t)(NAS_SL_LANDED_S * 1000);
    x->inhibited = an.inhibited;
    if (t->tracked)
        x->mil = has_mil(t->k.sp) || has_mil(t->k.sp2);
    /* line 2: the callsign of a correlated (or tagged) track, else its code */
    if (has_track(&an, c, t) && (correlates(t) || an.tagged) && !an.blanked)
        au_cpy(label, 16, t->label);
    else if (t->modec)
        (void)nas_dec(label, 16, nas_code_decimal(t->squawk), 4);
    else
        au_cpy(label, 16, "UNKN");
    x->label = label;
    return 0;
}

static void safety_pass(fctx *c)
{
    v2s_auto *u = c->u;
    const nas_sl_airport *ap = v2s_fac_surface(au_model(u->v), c->f->id);
    nas_sl_state st;
    nas_sl_rules rules;
    nas_sl_target *tg = NULL;
    nas_sl_class *cls = NULL;
    char (*label)[16] = NULL;
    nas_sl_alert *al = NULL;
    keys ks, gone;
    size_t n = 0, na = 0, i;
    state_of(u, c->f->id, &st);
    if (st.ninhib > 0 && nas_sl_expire(&st, u->now, inhibit_ms(u->v)) > 0) {
        buf b;
        buf_init(&b, 1024);
        nas_put_sl_state(&b, &st);
        (void)au_put_rec(u, c->f->id, NAS_FK_ASDEX_SAFETY, "", 0, &b);
        buf_free(&b);
    }
    if (ap == NULL)
        return;
    memset(&rules, 0, sizeof rules);
    rules.a = c->a;
    rules.cfg = strcmp(st.config, "limited") == 0 ? NULL : nas_artcc_rwy_cfg(c->a, c->fi, st.config);
    rules.pos = c->f->nslpos ? &c->a->slpos[c->f->slpos0] : NULL;
    rules.npos = c->f->nslpos;
    if (u->ntg) {
        tg = calloc(u->ntg, sizeof *tg);
        cls = calloc(u->ntg, sizeof *cls);
        label = calloc(u->ntg, sizeof *label);
    }
    al = calloc(MAX_ALERTS, sizeof *al);
    if ((u->ntg && (tg == NULL || cls == NULL || label == NULL)) || al == NULL)
        goto out;
    for (i = 0; i < u->ntg; i++)
        if (sl_target(c, &u->tg[i], &tg[n], label[n]) == 0)
            n++;
    for (i = 0; i < n; i++)
        nas_sl_classify(ap, &tg[i], &cls[i]);
    na = nas_sl_alerts(ap, &rules, &st, u->now, inhibit_ms(u->v), tg, cls, n, al, MAX_ALERTS);
    for (i = 0; i < na; i++) {
        nas_sl_alert old;
        uint32_t since = u->now;
        au_ca *k = au_ca_count(u, NAS_FK_ASDEX_ALERT, c->f->id, al[i].id, 0);
        slice s;
        buf b;
        if (au_rec_get(u->v, c->f->id, NAS_FK_ASDEX_ALERT, al[i].id, &s) && nas_read_sl_alert_rec(s, &old, &since) != 0)
            since = u->now;
        if (k != NULL)
            k->clear = 0;
        if (strlen(al[i].id) > 64)
            continue;
        buf_init(&b, 512);
        nas_put_sl_alert_rec(&b, &al[i], since);
        (void)au_put_rec(u, c->f->id, NAS_FK_ASDEX_ALERT, al[i].id, 0, &b);
        buf_free(&b);
    }
    /* alerts no longer found go after NAS_SL_CLEAR_PASSES passes */
    au_keys_of(u, c->f->id, NAS_FK_ASDEX_ALERT, &ks);
    memset(&gone, 0, sizeof gone);
    for (i = 0; i < ks.n; i++) {
        size_t k;
        au_ca *x;
        for (k = 0; k < na && strcmp(al[k].id, ks.k[i]) != 0; k++)
            ;
        if (k < na || (x = au_ca_count(u, NAS_FK_ASDEX_ALERT, c->f->id, ks.k[i], 1)) == NULL)
            continue;
        if (++x->clear >= NAS_SL_CLEAR_PASSES && u->budget > 0) {
            au_keys_add(&gone, ks.k[i]);
            au_ca_forget(u, x);
        }
    }
    au_keys_del(u, c->f->id, NAS_FK_ASDEX_ALERT, &gone);
    free(ks.k);
    if (ap->nbar > 0) {
        uint8_t in_use[NAS_SL_MAX_RWY], *on = calloc(ap->nbar, 1);
        if (on != NULL) {
            buf b;
            nas_sl_in_use(ap, cls, n, in_use);
            for (i = 0; i < ap->nbar; i++)
                on[i] = (uint8_t)nas_sl_bar_active(ap, &rules, in_use, i);
            buf_init(&b, 1024);
            nas_put_sl_holds_rec(&b, ap, on);
            (void)au_put_rec(u, c->f->id, NAS_FK_ASDEX_HOLD, "", 0, &b);
            buf_free(&b);
            free(on);
        }
    }
out:
    free(al);
    free(cls);
    free(tg);
    free(label);
}

/* ---- the pass ------------------------------------------------------------------------------------- */

void au_tower_run(v2s_auto *u, const nas_artcc *a)
{
    size_t fi;
    int sys;
    u->budget = TOWER_WRITES;
    for (fi = 0; fi < a->nfac; fi++) {
        const nas_fac *f = &a->fac[fi];
        fctx c;
        for (sys = 0; sys < 2; sys++) {
            memset(&c, 0, sizeof c);
            c.u = u;
            c.a = a;
            c.fi = (int)fi;
            c.f = f;
            c.sys = sys;
            if (sys == SYS_ASDEX) {
                if (!f->has_asdex || !f->has_tower)
                    continue;
                c.g = f->tower;
            } else {
                if (!f->has_said)
                    continue;
                c.g = f->said_tower;
            }
            coast_new(&c);
            coast_end(&c);
            suspend_pass(&c);
            if (sys == SYS_ASDEX)
                safety_pass(&c);
        }
    }
}

/* The ARTCC is run here from now (a new lease term): what its facilities
 * had in an earlier term (surface tracks, strips staffing) is stale. */
void au_tower_forget(v2s_auto *u, const char *artcc)
{
    const v2s_fmodel *md = au_model(u->v);
    const nas_artcc *a = md ? v2s_fac_artcc(md, artcc) : NULL;
    size_t i;
    if (a == NULL) {
        u->nsf = 0;
        u->nstf = 0;
        return;
    }
    for (i = 0; i < u->nsf;)
        if (nas_artcc_facility(a, u->sf[i].fac) >= 0)
            surf_drop(u, i);
        else
            i++;
    for (i = 0; i < u->nstf;)
        if (nas_artcc_facility(a, u->stf[i].fac) >= 0)
            u->stf[i] = u->stf[--u->nstf];
        else
            i++;
}
