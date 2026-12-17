/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The ERAM display: every pilot in view as a radar target with history,
 * every tracked one as a system track built from its shared v2 track
 * (owner, handoff, point-outs, interim altitude, scratchpad, assigned
 * code), and one data block per aircraft for this display's sector; and the
 * messages the client hands to the server, sent as the v2 ATC messages
 * every controller uses (so plaintext FSD controllers see the usual lines).
 *
 * Targets, tracks and blocks reach the client over the hub when they
 * appear or change; once a sweep (NAS_ERAM_SWEEP_US) targets and tracks get
 * a new position, over the UDP side channel when the client registered it
 * (else the hub), and the previous position becomes a history entry (sent
 * over UDP only).
 *
 * A track exists while a controller owns the target. Owners map to ERAM
 * sectors (and STARS TCPs) by the callsign and frequency of the facility
 * position a controller works; the rest are other controllers by callsign.
 *
 * What controllers share beyond the v2 track is in records (nasrec.h):
 * the fourth line of a data block (heading, speed, free text), local
 * interim, procedure and controller-entered reported altitudes, and the
 * last accepted handoff are the target's NAS_TRACK; a sector's dwell,
 * forced full data block, leader line, fourth-line suppression,
 * on-frequency mark and cleared point-outs are its ERAM_BLOCK for the
 * target; its velocity vector and CRR colour its ERAM_SECTOR. An observer
 * or inactive display changes only its own copy of those.
 *
 * The fourth line also goes on the target's one shared scratchpad, in the
 * forms other controller clients use ("H270", "S250", "0.79"), and what
 * such clients put there joins the fourth line (shared.c).
 */
#include "nas/internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"
#include "nas/eramgeo.h"
#include "nas/eramroute.h"
#include "nas/magvar.h"

#define NAS_ERAM_SWEEP_US 12000000ull     /* one radar sweep */
#define NAS_ERAM_RECENT_MS 60000u         /* how long a completed handoff shows */
#define NAS_ERAM_FREQS 8                  /* on-frequency sectors shown per track */
#define CM_PER_100FT 3048.0
#define CMS_PER_KT 51.4444
#define FPM_PER_CMS 1.9685
#define NAS_ERAM_COAST_MS 300000u         /* a coasting track is dropped after this */
#define NAS_ERAM_ROUTE_MS 30000u          /* route lines go this long after the last one was added */
#define NAS_ERAM_ROUTE_GRACE_MS 5000u     /*   and their records this long after that */
#define NAS_ERAM_CA_MS 5000u              /* a conflict alert pass */
#define NAS_ERAM_AUTO_US 1000000ull       /* the automation's clock */
#define NAS_ERAM_NEAR_NM 10.0             /* QT: a location this near a target associates with it */
#define NAS_ERAM_ROUTE_MIN 20             /* QU: the default route display (minutes) */

enum { K_TGT, K_TRK, K_BLK, K_N };

static const char *const CAT[K_N] = {"EramTargets", "EramTracks", "EramDataBlocks"};
static const char *const RECV[K_N] = {"ReceiveEramTargets", "ReceiveEramTracks", "ReceiveEramDataBlocks"};
static const char *const DEL[K_N] = {"DeleteEramTargets", "DeleteEramTracks", "DeleteEramDataBlocks"};

#define CAT_HIST "EramTargetHistories"
#define CAT_CONFIG "EramSectorConfiguration"

/* ---- lookups --------------------------------------------------------------------------- */

static nas_ac *acx(const v2c_aircraft *a) { return a ? (nas_ac *)a->user : NULL; }
static const nas_artcc *art(const nas *e) { return e->artcc_i >= 0 ? &e->artcc[e->artcc_i] : NULL; }
static uint64_t me(nas *e) { return e->c ? v2c_session(e->c) : 0; }
static int is_pilot(const v2c_aircraft *a) { return a != NULL && a->kind == V2_ROLE_PILOT && acx(a) != NULL; }
static const char *own_sector(const nas *e) { return e->pos && e->pos->has_eram ? e->pos->eram_sector : NULL; }
static double year_now(nas *e) { return nas_decimal_year((int64_t)nas_unix_s(e)); }
static uint32_t coast_ms(const nas *e) { return e->cfg.eram_coast_ms > 0 ? (uint32_t)e->cfg.eram_coast_ms : NAS_ERAM_COAST_MS; }
static uint32_t route_ms(const nas *e) { return e->cfg.eram_route_ms > 0 ? (uint32_t)e->cfg.eram_route_ms : NAS_ERAM_ROUTE_MS; }
static uint32_t ca_ms(const nas *e) { return e->cfg.eram_ca_ms > 0 ? (uint32_t)e->cfg.eram_ca_ms : NAS_ERAM_CA_MS; }

/* The ARTCC's conflict alert floor (feet; 0 none). */
static int ca_floor(const nas *e)
{
    const nas_artcc *a = e->artcc_i >= 0 ? &e->artcc[e->artcc_i] : NULL;
    int f = a != NULL ? nas_artcc_facility(a, a->id) : -1;
    return f >= 0 ? a->fac[f].ca_floor_ft : 0;
}

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char x = *a >= 'a' && *a <= 'z' ? (char)(*a - 32) : *a, y = *b >= 'a' && *b <= 'z' ? (char)(*b - 32) : *b;
        if (x != y)
            return 0;
    }
    return *a == *b;
}

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n = src ? strlen(src) : 0;
    if (n >= cap)
        n = cap - 1u;
    if (n)
        memcpy(dst, src, n);
    dst[n] = '\0';
}

static double lat_deg(uint32_t v) { return (double)v * (360.0 / 4294967296.0) - 90.0; }
static double lon_deg(uint32_t v) { return (double)(int32_t)v * (360.0 / 4294967296.0); }

static int has_sub(const nas_conn *c, const char *cat)
{
    size_t i;
    for (i = 0; c != NULL && i < c->nsubs; i++)
        if (strcmp(c->subs[i].category, cat) == 0)
            return 1;
    return 0;
}

static int ready(nas *e) { return nas_can_call(e->owner) && e->state == NAS_S_ONLINE && e->c != NULL; }

static int decode_plan(const nas_ac *x, v2_msg *m)
{
    return x->fp != NULL && v2_msg_decode(slice_make((const char *)x->fp, x->fp_len), m) == V2_MSG_OK ? 0 : -1;
}

/* ---- shared records ------------------------------------------------------------------- */

/* May this display change its sector's shared state? */
static int may_share(nas *e) { return e->active && strcmp(e->role, "Observer") != 0 && own_sector(e) != NULL; }

static int blk_key(const char *sector, const char *label, char key[NAS_FREC_KEY_MAX + 1])
{
    size_t a = strlen(sector), b = strlen(label);
    if (a == 0 || b == 0 || a + 1u + b > NAS_FREC_KEY_MAX)
        return -1;
    memcpy(key, sector, a);
    key[a] = '/';
    memcpy(key + a + 1u, label, b + 1u);
    return 0;
}

/* A sector's state on a target's data block (the defaults if none). */
static void blk_get(nas *e, const char *sector, const char *label, nas_blockrec *r)
{
    const nas_artcc *a = art(e);
    char key[NAS_FREC_KEY_MAX + 1];
    const nas_frec *f = NULL;
    if (a != NULL && sector != NULL && blk_key(sector, label, key) == 0)
        f = nas_frec_get(e, a->id, NAS_FK_ERAM_BLOCK, key);
    if (f == NULL || nas_read_blockrec(slice_make((const char *)f->val, f->len), r) != 0)
        nas_blockrec_init(r);
}

/* Write this display's sector's state on a's data block. 0, or -1. */
static int blk_put(nas *e, v2c_aircraft *a, nas_blockrec *r)
{
    const nas_artcc *ar = art(e);
    const nas_ac *x = acx(a);
    char key[NAS_FREC_KEY_MAX + 1];
    uint8_t i, n = 0;
    buf b;
    int rc;
    if (ar == NULL || own_sector(e) == NULL || blk_key(own_sector(e), a->label, key) != 0)
        return -1;
    /* point-outs the server has ended are forgotten */
    for (i = 0; i < r->ncleared; i++) {
        uint8_t j;
        int live = 0;
        for (j = 0; x->have_track && j < x->trk.npo; j++)
            live |= x->trk.po[j].from == r->cleared[i][0] && x->trk.po[j].to == r->cleared[i][1];
        if (live) {
            r->cleared[n][0] = r->cleared[i][0];
            r->cleared[n][1] = r->cleared[i][1];
            n++;
        }
    }
    r->ncleared = n;
    buf_init(&b, 256);
    nas_put_blockrec(&b, r);
    rc = nas_rec_put(e, ar->id, NAS_FK_ERAM_BLOCK, key, a->session, &b);
    buf_free(&b);
    return rc;
}

/* What this display shows of a data block: its sector's, or its own. */
static void blk_view(nas *e, const v2c_aircraft *a, nas_blockrec *r)
{
    const nas_ac *x = acx(a);
    if (x->eram.ovl && !may_share(e)) {
        nas_blockrec_init(r);
        r->dwell = x->eram.o_dwell;
        r->hsf_off = x->eram.o_hsf_off;
        r->leader = x->eram.o_leader;
        r->length = x->eram.o_length;
        r->fdb_owner = x->eram.o_fdb;
        if (own_sector(e) != NULL) { /* the sector's cleared point-outs still apply */
            nas_blockrec sec;
            blk_get(e, own_sector(e), a->label, &sec);
            r->ncleared = sec.ncleared;
            memcpy(r->cleared, sec.cleared, sizeof r->cleared);
        }
        return;
    }
    blk_get(e, own_sector(e), a->label, r);
}

/* A change to what this display shows of a data block: begin with what it
 * shows, then end, which writes the sector's record (or, for a display
 * that may not, keeps the change as its own). 0, or -1. */
static void blk_begin(nas *e, const v2c_aircraft *a, nas_blockrec *r) { blk_view(e, a, r); }

static int blk_end(nas *e, v2c_aircraft *a, nas_blockrec *r)
{
    nas_ac *x = acx(a);
    if (may_share(e)) {
        x->eram.ovl = 0;
        if (blk_put(e, a, r) != 0)
            return -1;
    } else {
        x->eram.ovl = 1;
        x->eram.o_dwell = r->dwell;
        x->eram.o_hsf_off = r->hsf_off;
        x->eram.o_leader = r->leader;
        x->eram.o_length = r->length;
        x->eram.o_fdb = r->fdb_owner;
    }
    return 0;
}

/* ---- tracks apart from their targets (ERAM_TRK) ---------------------------------------- */

/* A callsign's record track (1), or 0. */
static int etrk_get(nas *e, const char *label, nas_etrkrec *r)
{
    const nas_artcc *a = art(e);
    const nas_frec *f = a != NULL && label != NULL ? nas_frec_get(e, a->id, NAS_FK_ERAM_TRK, label) : NULL;
    return f != NULL && nas_read_etrkrec(slice_make((const char *)f->val, f->len), r) == 0;
}

static int etrk_put(nas *e, const char *label, uint64_t subject, const nas_etrkrec *r)
{
    const nas_artcc *a = art(e);
    buf b;
    int rc;
    if (a == NULL)
        return -1;
    buf_init(&b, 256);
    nas_put_etrkrec(&b, r);
    rc = nas_rec_put(e, a->id, NAS_FK_ERAM_TRK, label, subject, &b);
    buf_free(&b);
    return rc;
}

static void etrk_del(nas *e, const char *label)
{
    const nas_artcc *a = art(e);
    if (a != NULL && nas_frec_get(e, a->id, NAS_FK_ERAM_TRK, label) != NULL)
        nas_frec_del(e, a->id, NAS_FK_ERAM_TRK, label);
}

/* Where a record track is now: a coasting one dead reckoned. */
static nas_geo etrk_where(nas *e, const nas_etrkrec *r)
{
    nas_geo g;
    g.lat = r->lat;
    g.lon = r->lon;
    if (r->mode == NAS_ETRK_COAST && r->gs_kt > 0) {
        double h = (double)(uint32_t)(nas_net_ms(e) - r->start_ms) / 3600000.0;
        g = nas_rt_dest(r->lat, r->lon, r->trk_deg, (double)r->gs_kt * h);
    }
    return g;
}

/* Is a handoff accepted lately to be shown (the new owner still has it)? */
static uint64_t recent_peer(nas *e, const nas_ac *x, const nas_trackrec *r)
{
    if (r->ho_to == 0 || !x->have_track || x->trk.owner != r->ho_to ||
        (uint32_t)(nas_net_ms(e) - r->ho_at_ms) >= NAS_ERAM_RECENT_MS)
        return 0;
    return r->ho_to;
}

/* A sector as the client knows it: an ERAM sector, a STARS TCP, or (for a
 * controller on neither) its callsign. */

void nas_sector_spec_of(nas *e, uint64_t s, nas_sector_spec *o, char cs[CS_BUF])
{
    const nas_artcc *a = art(e);
    const char *label = "";
    const nas_pos *p = nas_pos_of(e, s, NULL, &label);
    memset(o, 0, sizeof *o);
    if (a != NULL && p != NULL && p->has_stars) {
        const nas_tcp *t = nas_artcc_tcp(a, p->tcp);
        int sf = nas_artcc_stars_facility(a, p->fac);
        if (t != NULL && sf >= 0) {
            o->facility = a->fac[sf].id;
            o->has_subset = 1;
            o->subset = t->subset;
            o->sector = t->sector;
            return;
        }
    }
    if (a != NULL && p != NULL && p->has_eram) {
        o->facility = a->id;
        o->sector = p->eram_sector;
        return;
    }
    if (label[0])
        copy_str(cs, CS_BUF, label);
    else
        nas_hex64(cs, s);
    o->facility = "";
    o->sector = cs;
}

/* ---- records ------------------------------------------------------------------------------ */

typedef struct {
    double lat, lon;
    int has_alt, alt, has_beacon, beacon, symbol;
    int has_vs, vs, has_gs, gs, has_trk;
    double trk;
    int spc;
} sample;

static int is_spc(uint16_t code) { return code == 07500u || code == 07600u || code == 07700u; }
static int owned(const nas_ac *x) { return x->have_track && x->trk.owner != 0; }

/* Is the target correlated with its flight plan: paired with its track? */
static int correlated(const nas_ac *x) { return x->fp != NULL && owned(x); }

static int take_sample(nas *e, v2c_aircraft *a, sample *s)
{
    nas_ac *x = acx(a);
    const v2_discrete *d = &a->m.disc;
    v2_pose p;
    double vn, ve, gs;
    memset(s, 0, sizeof *s);
    if (x == NULL || e->c == NULL || !a->have_state || v2c_pose(e->c, a, nas_now(e), &p) != 0)
        return -1;
    s->lat = lat_deg(p.lat);
    s->lon = lon_deg(p.lon);
    if (d->xpdr_mode == V2_XPDR_STANDBY) {
        s->symbol = nas_eram_symbol(0, 0, x->fp != NULL && owned(x), 0, 0, 0, 0);
    } else {
        const nas_artcc *ar = art(e);
        s->has_alt = 1;
        s->alt = (int)floor((double)p.alt / CM_PER_100FT + 0.5);
        s->has_beacon = 1;
        s->beacon = nas_code_decimal(d->xpdr_code);
        s->spc = is_spc(d->xpdr_code);
        s->symbol = nas_eram_symbol(1, d->xpdr_mode == V2_XPDR_IDENT, correlated(x), s->beacon, s->alt * 100,
                                    ca_floor(e),
                                    ar != NULL && nas_eram_reduced(ar->asr, ar->nasr, s->lat, s->lon, s->alt * 100));
        s->has_vs = 1;
        s->vs = (int)floor((double)p.vu * FPM_PER_CMS + 0.5);
    }
    vn = (double)p.vn;
    ve = (double)p.ve;
    gs = sqrt(vn * vn + ve * ve) / CMS_PER_KT;
    s->has_gs = 1;
    s->gs = (int)floor(gs + 0.5);
    if (gs >= 1.0) {
        double h = atan2(ve, vn) * (180.0 / 3.14159265358979323846);
        s->has_trk = 1;
        s->trk = h < 0 ? h + 360.0 : h;
    }
    return 0;
}

static int fill_target(nas *e, v2c_aircraft *a, nas_eram_target *t)
{
    sample s;
    if (take_sample(e, a, &s) != 0)
        return -1;
    memset(t, 0, sizeof *t);
    t->aircraft_id = acx(a)->name;
    t->adsb_id = s.has_beacon ? acx(a)->name : NULL; /* broadcast while the transponder is on */
    t->has_beacon = s.has_beacon;
    t->beacon = s.beacon;
    t->has_alt = s.has_alt;
    t->alt = s.alt;
    t->has_vs = s.has_vs;
    t->vs = s.vs;
    t->lat = s.lat;
    t->lon = s.lon;
    t->has_gs = s.has_gs;
    t->gs = s.gs;
    t->has_trk = s.has_trk;
    t->trk = s.trk;
    t->symbol = s.symbol;
    t->blink_spc = s.spc;
    return 0;
}

/* The altitude the aircraft is assigned, in feet: the track's final
 * altitude, else its plan's (0: none). */
static uint32_t assigned_ft(const nas_ac *x)
{
    v2_msg m;
    if (x->have_track && x->trk.final_alt > 0)
        return x->trk.final_alt;
    if (decode_plan(x, &m) == 0) {
        char alt[17];
        nas_alt pa;
        size_t n = m.u.fp.plan.alt.n < sizeof alt - 1u ? m.u.fp.plan.alt.n : sizeof alt - 1u;
        memcpy(alt, m.u.fp.plan.alt.p, n);
        alt[n] = '\0';
        nas_alt_parse(alt, &pa);
        if (pa.has_alt && !pa.has_low)
            return (uint32_t)pa.alt * 100u;
    }
    return 0;
}

/* The reached-assigned-altitude latch: set within 200 ft of the assigned
 * altitude, cleared when that changes. 1 if it changed. */
static int update_reached(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    uint32_t want = assigned_ft(x);
    uint8_t before = x->eram.reached;
    sample s;
    if (want != x->eram.reached_for) {
        x->eram.reached_for = want;
        x->eram.reached = 0;
    }
    if (want > 0 && take_sample(e, a, &s) == 0 && s.has_alt && abs(s.alt * 100 - (int)want) <= 200)
        x->eram.reached = 1;
    return before != x->eram.reached;
}

typedef struct {
    nas_eram_track t;
    nas_owner_buf owner, peer, recent;
    nas_eram_pointout po[V2_MAX_POINTOUTS];
    char po_id[V2_MAX_POINTOUTS][33];
    char po_cs[V2_MAX_POINTOUTS][2][CS_BUF];
    const char *freq[NAS_ERAM_FREQS];
    char freq_buf[NAS_ERAM_FREQS][NAS_FREC_KEY_MAX + 1];
    nas_trackrec rec;
} trk_buf;

static int po_cleared(const nas_blockrec *r, const v2_track_po *p)
{
    uint8_t i;
    for (i = 0; i < r->ncleared; i++)
        if (r->cleared[i][0] == p->from && r->cleared[i][1] == p->to)
            return 1;
    return 0;
}

/* The sectors that marked the target on their frequency. */
static size_t on_freq_sectors(nas *e, const char *label, trk_buf *s)
{
    const nas_artcc *a = art(e);
    size_t i, n = 0, ln = strlen(label);
    for (i = 0; a != NULL && i < nas_frec_count(e) && n < NAS_ERAM_FREQS; i++) {
        const nas_frec *r = nas_frec_at(e, i);
        size_t kn;
        nas_blockrec b;
        if (r->kind != NAS_FK_ERAM_BLOCK || strcmp(r->fac, a->id) != 0)
            continue;
        kn = strlen(r->key);
        if (kn <= ln + 1u || r->key[kn - ln - 1u] != '/' || strcmp(r->key + kn - ln, label) != 0 ||
            nas_read_blockrec(slice_make((const char *)r->val, r->len), &b) != 0 || !b.on_freq)
            continue;
        memcpy(s->freq_buf[n], r->key, kn - ln - 1u);
        s->freq_buf[n][kn - ln - 1u] = '\0';
        s->freq[n] = s->freq_buf[n];
        n++;
    }
    return n;
}

static void po_id(char out[33], const v2_track_po *p)
{
    nas_hex64(out, p->from);
    nas_hex64(out + 16, p->to);
}

static int fill_track(nas *e, v2c_aircraft *a, trk_buf *s)
{
    nas_ac *x = acx(a);
    nas_eram_track *t = &s->t;
    nas_trackrec *r = &s->rec;
    nas_blockrec blk;
    uint64_t recent;
    sample sm;
    uint8_t i;
    memset(s, 0, sizeof *s);
    if (!owned(x) || take_sample(e, a, &sm) != 0)
        return -1;
    (void)nas_trk_get(e, a->label, r);
    blk_view(e, a, &blk);
    t->aircraft_id = x->name;
    t->correlated = x->fp != NULL;
    nas_owner_of_t(e, x->trk.owner, a->session, x->trk.owner_label, &s->owner);
    t->owner = &s->owner.o;
    t->lat = sm.lat;
    t->lon = sm.lon;
    t->has_alt = sm.has_alt;
    t->alt = sm.alt;
    t->reached = x->eram.reached;
    t->has_gs = sm.has_gs;
    t->gs = sm.gs;
    t->has_trk = sm.has_trk;
    t->trk = sm.trk;
    t->voice = nas_voice_of(x);
    if (x->trk.handoff_to != 0) {
        nas_owner_of(e, x->trk.handoff_to, NULL, &s->peer);
        t->handoff_peer = &s->peer.o;
    }
    recent = recent_peer(e, x, r);
    x->eram.recent_shown = recent != 0;
    if (recent != 0) {
        nas_owner_of(e, recent, NULL, &s->recent);
        t->recent_peer = &s->recent.o;
        t->recent_forced = r->ho_forced;
    }
    for (i = 0; i < x->trk.npo; i++) {
        const v2_track_po *p = &x->trk.po[i];
        nas_eram_pointout *o = &s->po[t->npo];
        if (p->status == V2_PO_REJECTED || po_cleared(&blk, p))
            continue;
        po_id(s->po_id[t->npo], p);
        o->id = s->po_id[t->npo];
        nas_sector_spec_of(e, p->from, &o->from, s->po_cs[t->npo][0]);
        nas_sector_spec_of(e, p->to, &o->to, s->po_cs[t->npo][1]);
        o->acknowledged = p->status == V2_PO_ACCEPTED;
        t->npo++;
    }
    t->po = s->po;
    t->has_cera = r->cera >= 0;
    t->cera = r->cera;
    t->has_local = r->local >= 0;
    t->local = r->local;
    t->has_proc = r->proc >= 0;
    t->proc = r->proc;
    if (x->trk.temp_alt > 0) {
        t->has_interim = 1;
        t->interim = (int)((x->trk.temp_alt + 50u) / 100u);
    }
    t->scratchpad = r->text[0] ? r->text : NULL;
    t->heading = r->heading[0] ? r->heading : NULL;
    t->speed = r->speed[0] ? r->speed : NULL;
    t->non_freq = on_freq_sectors(e, a->label, s);
    t->on_freq = t->non_freq ? s->freq : NULL;
    return 0;
}

/* ---- quick look, CRR groups, conflicts as blocks show them ----------------------------------- */

/* Does a sector as typed ("37", "C37", another ARTCC's "Z12") name the
 * ERAM sector of an ARTCC? */
static int sector_named(nas *e, const char *typed, const char *facility, const char *sector)
{
    size_t i;
    if (facility == NULL || sector == NULL)
        return 0;
    for (i = 0; i < e->nartcc; i++) {
        const nas_artcc *a = &e->artcc[i];
        size_t n = strlen(a->nas_id);
        if (strcmp(a->id, facility) != 0)
            continue;
        if (n > 0 && strncmp(typed, a->nas_id, n) == 0 && ieq(typed + n, sector))
            return 1;
        return art(e) == a && ieq(typed, sector);
    }
    return 0;
}

/* The quick look list this display shows: its sector's, or its own. */
static void ql_view(nas *e, nas_eqlrec *r)
{
    const nas_artcc *a = art(e);
    const nas_frec *f;
    if (e->eram.have_ql && !may_share(e)) {
        *r = e->eram.ql;
        return;
    }
    f = a != NULL && own_sector(e) != NULL ? nas_frec_get(e, a->id, NAS_FK_ERAM_QL, own_sector(e)) : NULL;
    if (f == NULL || nas_read_eqlrec(slice_make((const char *)f->val, f->len), r) != 0)
        memset(r, 0, sizeof *r);
}

/* Is a track owned by a sector this display quick-looks? */
static int quick_looked(nas *e, const nas_ac *x)
{
    nas_eqlrec q;
    nas_owner_buf ob;
    uint8_t i;
    if (!owned(x))
        return 0;
    ql_view(e, &q);
    if (q.n == 0)
        return 0;
    nas_owner_of_t(e, x->trk.owner, x->session, x->trk.owner_label, &ob);
    for (i = 0; i < q.n; i++)
        if (sector_named(e, q.sector[i], ob.o.facility, ob.o.sector))
            return 1;
    return 0;
}

/* The CRR group of this display's sector an aircraft is in (NULL none). */
static const char *crr_of(nas *e, const char *name, char out[8])
{
    const nas_artcc *a = art(e);
    const char *sec = own_sector(e);
    size_t i, sn = sec ? strlen(sec) : 0;
    for (i = 0; a != NULL && sec != NULL && i < nas_frec_count(e); i++) {
        const nas_frec *f = nas_frec_at(e, i);
        nas_ecrrrec g;
        uint8_t j;
        if (f->kind != NAS_FK_ERAM_CRR || strcmp(f->fac, a->id) != 0 || strncmp(f->key, sec, sn) != 0 ||
            f->key[sn] != '/' || nas_read_ecrrrec(slice_make((const char *)f->val, f->len), &g) != 0)
            continue;
        for (j = 0; j < g.n; j++)
            if (strcmp(g.member[j], name) == 0) {
                copy_str(out, 8, f->key + sn + 1);
                return out;
            }
    }
    return NULL;
}

/* An aircraft's conflict alert status: of the pairs it is in, the
 * controlled-controlled ones first; *with_tracked: a partner is tracked. */
static int conflict_of(nas *e, const v2c_aircraft *a, int *with_tracked)
{
    const nas_artcc *ar = art(e);
    size_t i;
    int st = NAS_ECS_NONE;
    *with_tracked = 0;
    for (i = 0; ar != NULL && i < nas_frec_count(e); i++) {
        const nas_frec *f = nas_frec_at(e, i);
        char k[NAS_FREC_KEY_MAX + 1], *slash;
        const char *other;
        v2c_aircraft *b;
        if (f->kind != NAS_FK_ERAM_CA || strcmp(f->fac, ar->id) != 0)
            continue;
        copy_str(k, sizeof k, f->key);
        if ((slash = strchr(k, '/')) == NULL)
            continue;
        *slash = '\0';
        if (strcmp(k, a->label) == 0)
            other = slash + 1;
        else if (strcmp(slash + 1, a->label) == 0)
            other = k;
        else
            continue;
        b = nas_find_label(e, other);
        if (!is_pilot(b))
            continue;
        if (owned(acx(b)))
            *with_tracked = 1;
        if (owned(acx(a)) && owned(acx(b)))
            st = NAS_ECS_CONTROLLED;
        else if (st == NAS_ECS_NONE)
            st = NAS_ECS_UNCONTROLLED;
    }
    return st;
}

static int pending_po_to_me(nas *e, const nas_ac *x, const nas_blockrec *blk)
{
    uint8_t i;
    for (i = 0; x->have_track && i < x->trk.npo; i++)
        if (nas_mine(e, x->trk.po[i].to, 0) && x->trk.po[i].status == V2_PO_PENDING &&
            !po_cleared(blk, &x->trk.po[i]))
            return 1;
    return 0;
}

/* Which data block this sector sees: a full one for its own tracks and
 * those offered or pointed out to it (or brought up by hand); a paired
 * limited one for other tracks; an unpaired one for targets without a
 * track and plan. */
static int block_format_of(nas *e, const v2c_aircraft *a, const nas_blockrec *blk)
{
    const nas_ac *x = acx(a);
    if (!owned(x) || x->fp == NULL) {
        int tracked;
        /* a Mode C intruder in conflict with a tracked flight */
        if (!owned(x) && a->have_state && a->m.disc.xpdr_mode != V2_XPDR_STANDBY &&
            conflict_of(e, a, &tracked) != NAS_ECS_NONE && tracked)
            return NAS_EDB_CDB;
        return NAS_EDB_UNPAIRED_LDB;
    }
    if (nas_mine(e, x->trk.owner, x->session) || nas_mine(e, x->trk.handoff_to, 0) || pending_po_to_me(e, x, blk) ||
        blk->po_held || (blk->fdb_owner != 0 && blk->fdb_owner == x->trk.owner) || quick_looked(e, x))
        return NAS_EDB_FDB;
    return NAS_EDB_PAIRED_LDB;
}

static int block_format(nas *e, const v2c_aircraft *a)
{
    nas_blockrec blk;
    blk_view(e, a, &blk);
    return block_format_of(e, a, &blk);
}

static void fill_block(nas *e, const v2c_aircraft *a, nas_eram_block *d, char crr[8])
{
    const nas_ac *x = acx(a);
    nas_blockrec blk;
    int tracked;
    blk_view(e, a, &blk);
    memset(d, 0, sizeof *d);
    d->id = x->name;
    d->aircraft_id = x->name;
    d->format = block_format_of(e, a, &blk);
    d->leader = blk.leader > 0 ? blk.leader : NAS_ERAM_LEADER_DEFAULT;
    d->length = blk.length >= 0 ? blk.length : NAS_ERAM_LENGTH_DEFAULT;
    d->suppress_4th = blk.hsf_off;
    d->dwell = blk.dwell;
    d->halo = blk.halo;
    d->conflict = conflict_of(e, a, &tracked);
    d->crr = d->format == NAS_EDB_FDB ? crr_of(e, x->name, crr) : NULL;
}

static int has_etrk(nas *e, const v2c_aircraft *a)
{
    nas_etrkrec r;
    return etrk_get(e, a->label, &r);
}

/* Does the client get this kind for a? A track apart from its target (and
 * its block) is a record track, sent by itself. */
static int wants(nas *e, v2c_aircraft *a, int k)
{
    if (!is_pilot(a) || !a->have_state)
        return 0;
    if (k != K_TGT && has_etrk(e, a))
        return 0;
    return k != K_TRK || owned(acx(a));
}

/* Write a's record of kind k (it is wanted). -1: nothing written. */
static int put_kind(nas *e, v2c_aircraft *a, int k, buf *b, int enc)
{
    switch (k) {
    case K_TGT: {
        nas_eram_target t;
        if (fill_target(e, a, &t) != 0)
            return -1;
        nas_put_eram_target(b, &t, enc);
        return 0;
    }
    case K_TRK: {
        trk_buf *t = malloc(sizeof *t);
        int rc = -1;
        if (t != NULL && fill_track(e, a, t) == 0) {
            nas_put_eram_track(b, &t->t, enc);
            rc = 0;
        }
        free(t);
        return rc;
    }
    default: {
        nas_eram_block d;
        char crr[8];
        fill_block(e, a, &d, crr);
        nas_put_eram_block(b, &d, enc);
        acx(a)->eram.fmt = (uint8_t)(d.format + 1);
        return 0;
    }
    }
}

static uint32_t gen_now(nas *e, int k)
{
    if (e->eram.gen[k] == 0)
        e->eram.gen[k] = 1;
    return e->eram.gen[k];
}

static int client_has(nas *e, const nas_ac *x, int k) { return x->eram.gen[k] != 0 && x->eram.gen[k] == e->eram.gen[k]; }

static void delete_kind(nas *e, int k, const char *id)
{
    nas_conn *c = e->owner;
    size_t i;
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, CAT[k]) != 0)
            continue;
        b = nas_call(c, DEL[k], 2);
        nas_topic_put(b, &c->subs[i]);
        mp_array(b, 1);
        mp_str(b, id);
        nas_call_send(c);
    }
}

/* Delete every entity the client has for a, under the name it knows. */
static void forget(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    nas_conn *c = e->owner;
    int k;
    size_t i;
    if (x == NULL)
        return;
    if (ready(e) && x->eram.sent[0]) {
        for (k = 0; k < K_N; k++)
            if (client_has(e, x, k))
                delete_kind(e, k, x->eram.sent);
        if (x->eram.nhist > 0)
            for (i = 0; i < c->nsubs; i++) {
                buf *b;
                uint8_t h;
                if (strcmp(c->subs[i].category, CAT_HIST) != 0)
                    continue;
                b = nas_call(c, "DeleteEramTargetHistoryEntries", 2);
                nas_topic_put(b, &c->subs[i]);
                mp_array(b, x->eram.nhist);
                for (h = 0; h < x->eram.nhist; h++) {
                    char id[48], seq[12];
                    (void)nas_dec(seq, sizeof seq, (long long)x->eram.hist[h], 0);
                    nas_cat(id, sizeof id, x->id, "-", seq, (const char *)NULL);
                    mp_str(b, id);
                }
                nas_call_send(c);
            }
    }
    for (k = 0; k < K_N; k++)
        x->eram.gen[k] = 0;
    x->eram.fmt = 0;
    x->eram.nhist = 0;
    x->eram.sent[0] = '\0';
}

/* One entity of kind k for a, to every subscription of its kind: sent if
 * wanted, deleted if the client has it and it is no longer wanted. */
static void push_one(nas *e, v2c_aircraft *a, int k)
{
    nas_conn *c = e->owner;
    nas_ac *x = acx(a);
    size_t i;
    int any = 0;
    if (!ready(e) || x == NULL || !has_sub(c, CAT[k]))
        return;
    if (x->eram.sent[0] && strcmp(x->eram.sent, x->name) != 0)
        forget(e, a); /* renamed: the client knows it by its old name */
    if (!wants(e, a, k)) {
        if (client_has(e, x, k))
            delete_kind(e, k, x->eram.sent);
        x->eram.gen[k] = 0;
        if (k == K_BLK)
            x->eram.fmt = 0;
        return;
    }
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, CAT[k]) != 0)
            continue;
        b = nas_call(c, RECV[k], 2);
        nas_topic_put(b, &c->subs[i]);
        mp_array(b, 1);
        if (put_kind(e, a, k, b, NAS_ENC_HUB) != 0)
            mp_nil(b); /* never: wanted means it has a state */
        nas_call_send(c);
        any = 1;
    }
    if (any) {
        x->eram.gen[k] = gen_now(e, k);
        copy_str(x->eram.sent, sizeof x->eram.sent, x->name);
    }
}

static void push_all_kinds(nas *e, v2c_aircraft *a)
{
    int k;
    for (k = 0; k < K_N; k++)
        push_one(e, a, k);
}

/* ---- whole topics -------------------------------------------------------------------------- */

typedef struct {
    nas *e;
    int k;
    buf *b;
    uint32_t n;
    int only_missing;
} walk_ctx;

static int walk_wants(walk_ctx *w, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    if (!wants(w->e, a, w->k))
        return 0;
    if (x->eram.sent[0] && strcmp(x->eram.sent, x->name) != 0)
        return 0; /* renamed: push_one settles it */
    return !w->only_missing || !client_has(w->e, x, w->k);
}

static void count_one(void *ctx, v2c_aircraft *a)
{
    walk_ctx *w = ctx;
    if (walk_wants(w, a))
        w->n++;
}

static void put_one(void *ctx, v2c_aircraft *a)
{
    walk_ctx *w = ctx;
    nas_ac *x = acx(a);
    if (w->n == 0 || !walk_wants(w, a))
        return;
    if (put_kind(w->e, a, w->k, w->b, NAS_ENC_HUB) != 0)
        mp_nil(w->b);
    x->eram.gen[w->k] = w->e->eram.gen[w->k];
    copy_str(x->eram.sent, sizeof x->eram.sent, x->name);
    w->n--;
}

/* Every wanted entity of kind k in one call to one subscription. */
static void send_all(nas *e, nas_conn *c, const nas_topic *t, int k, int only_missing)
{
    walk_ctx w;
    buf *b;
    memset(&w, 0, sizeof w);
    w.e = e;
    w.k = k;
    w.only_missing = only_missing;
    v2c_each(e->c, count_one, &w);
    if (w.n == 0 && only_missing)
        return;
    (void)gen_now(e, k);
    b = nas_call(c, RECV[k], 2);
    nas_topic_put(b, t);
    mp_array(b, w.n);
    w.b = b;
    v2c_each(e->c, put_one, &w);
    while (w.n > 0) { /* never: keep the count right */
        mp_nil(b);
        w.n--;
    }
    nas_call_send(c);
}

static void push_topic(nas *e, nas_conn *c, const nas_topic *t, int k)
{
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner || e->c == NULL)
        return;
    if (++e->eram.gen[k] == 0)
        e->eram.gen[k] = 1;
    send_all(e, c, t, k, 0);
}

void nas_eram_push_targets(nas *e, nas_conn *c, const nas_topic *t) { push_topic(e, c, t, K_TGT); }
static void push_vtracks(nas *e, nas_conn *c);

void nas_eram_push_tracks(nas *e, nas_conn *c, const nas_topic *t)
{
    push_topic(e, c, t, K_TRK);
    push_vtracks(e, c);
}

void nas_eram_push_blocks(nas *e, nas_conn *c, const nas_topic *t)
{
    push_topic(e, c, t, K_BLK);
    push_vtracks(e, c);
}

/* ---- keyed lists: route lines, CRR groups, conflicts, record tracks ---------------------------- */

#define LIST_MAX NAS_ERAM_SHOWN

/* What a list should hold now: ids and their encoded entities (two per id
 * for record tracks: the track and its block). */
typedef struct {
    size_t n;
    char id[LIST_MAX][65];
    buf ent[LIST_MAX][2];
} want_list;

static void wl_init(want_list *w) { w->n = 0; }

static buf *wl_add(want_list *w, const char *id)
{
    size_t i = w->n;
    if (i == LIST_MAX)
        return NULL;
    copy_str(w->id[i], sizeof w->id[i], id);
    buf_init(&w->ent[i][0], 256);
    buf_init(&w->ent[i][1], 64);
    w->n++;
    return w->ent[i];
}

static void wl_free(want_list *w)
{
    size_t i;
    for (i = 0; i < w->n; i++) {
        buf_free(&w->ent[i][0]);
        buf_free(&w->ent[i][1]);
    }
    w->n = 0;
}

static uint32_t sig_of(const buf *a, const buf *b)
{
    uint32_t h = 2166136261u;
    size_t i;
    for (i = 0; i < a->len; i++)
        h = (h ^ (uint8_t)a->p[i]) * 16777619u;
    for (i = 0; i < b->len; i++)
        h = (h ^ (uint8_t)b->p[i]) * 16777619u;
    return h ? h : 1u;
}

static long shown_find(const nas_eram_shown *sh, const char *id)
{
    size_t i;
    for (i = 0; i < sh->n; i++)
        if (strcmp(sh->id[i], id) == 0)
            return (long)i;
    return -1;
}

/* Calls on every subscription of a category: the changed entities (part
 * 0 or 1 of each), then the ids gone. */
static void list_calls(nas *e, const char *cat, const char *recv, const char *del, const want_list *w,
                       const int *changed, int part, const char *const *gone, size_t ngone)
{
    nas_conn *c = e->owner;
    size_t i, j, nch = 0;
    for (j = 0; j < w->n; j++)
        nch += changed[j] != 0;
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, cat) != 0)
            continue;
        if (nch > 0) {
            b = nas_call(c, recv, 2);
            nas_topic_put(b, &c->subs[i]);
            mp_array(b, (uint32_t)nch);
            for (j = 0; j < w->n; j++)
                if (changed[j])
                    buf_put(b, w->ent[j][part].p, w->ent[j][part].len);
            nas_call_send(c);
        }
        if (ngone > 0 && del != NULL) {
            b = nas_call(c, del, 2);
            nas_topic_put(b, &c->subs[i]);
            mp_array(b, (uint32_t)ngone);
            for (j = 0; j < ngone; j++)
                mp_str(b, gone[j]);
            nas_call_send(c);
        }
    }
}

/* Bring the client's list to w. keep(id): an id gone from the list that
 * another path serves now (not deleted). */
static void list_sync(nas *e, nas_eram_shown *sh, const char *const cat[2], const char *const recv[2],
                      const char *const del[2], want_list *w, int (*keep)(nas *e, const char *id))
{
    int changed[LIST_MAX];
    const char *gone[LIST_MAX];
    nas_eram_shown next;
    size_t i, ngone = 0, any = 0;
    int part;
    memset(&next, 0, sizeof next);
    for (i = 0; i < w->n; i++) {
        uint32_t sg = sig_of(&w->ent[i][0], &w->ent[i][1]);
        long at = shown_find(sh, w->id[i]);
        changed[i] = at < 0 || sh->sig[at] != sg;
        any += (size_t)changed[i];
        copy_str(next.id[next.n], sizeof next.id[0], w->id[i]);
        next.sig[next.n++] = sg;
    }
    for (i = 0; i < sh->n; i++)
        if (shown_find(&next, sh->id[i]) < 0 && (keep == NULL || !keep(e, sh->id[i])))
            gone[ngone++] = sh->id[i];
    if (ready(e) && (any > 0 || ngone > 0))
        for (part = 0; part < 2 && cat[part] != NULL; part++)
            list_calls(e, cat[part], recv[part], del[part], w, changed, part, gone, ngone);
    *sh = next;
}

/* The sector a per-sector list is for. */
static const char *list_sector(nas *e) { return own_sector(e) != NULL ? own_sector(e) : ""; }

/* Records of a kind under "sector/" in this ARTCC: f, and the name after the slash. */
static const char *under_sector(nas *e, const nas_frec *f, uint8_t kind, const char *sector)
{
    const nas_artcc *a = art(e);
    size_t n = strlen(sector);
    if (a == NULL || f->kind != kind || strcmp(f->fac, a->id) != 0 || n == 0 || strncmp(f->key, sector, n) != 0 ||
        f->key[n] != '/')
        return NULL;
    return f->key + n + 1;
}

/* Route lines: those added within NAS_ERAM_ROUTE_MS of the newest, chained
 * (each within that of the next newer one), while the newest is younger
 * than that. */
static int line_visible(nas *e, uint32_t added, const uint32_t *all, size_t n)
{
    uint32_t now = nas_net_ms(e), lim = route_ms(e), cut;
    size_t i;
    int moved = 1;
    uint32_t newest = 0;
    int have = 0;
    for (i = 0; i < n; i++)
        if (!have || (int32_t)(all[i] - newest) > 0) {
            newest = all[i];
            have = 1;
        }
    if (!have || (uint32_t)(now - newest) >= lim)
        return 0;
    cut = newest;
    while (moved) { /* walk back through the chain */
        moved = 0;
        for (i = 0; i < n; i++)
            if ((int32_t)(all[i] - cut) < 0 && (uint32_t)(cut - all[i]) < lim) {
                cut = all[i];
                moved = 1;
            }
    }
    return (int32_t)(added - cut) >= 0;
}

static nas_erouterec *line_scratch(void) { return malloc(sizeof(nas_erouterec)); }

static void want_lines(nas *e, want_list *w)
{
    const char *sec = list_sector(e);
    uint32_t at[LIST_MAX];
    size_t n = 0, i;
    int local = !may_share(e);
    nas_erouterec *r = line_scratch();
    if (r == NULL)
        return;
    /* the times first: visibility is by the whole group */
    if (local) {
        for (i = 0; i < NAS_ERAM_LOCAL_LINES; i++)
            if (e->eram.local_line[i] != NULL && n < LIST_MAX)
                at[n++] = e->eram.local_line[i]->added_ms;
    } else {
        for (i = 0; i < nas_frec_count(e) && n < LIST_MAX; i++) {
            const nas_frec *f = nas_frec_at(e, i);
            if (under_sector(e, f, NAS_FK_ERAM_ROUTE, sec) != NULL &&
                nas_read_erouterec(slice_make((const char *)f->val, f->len), r) == 0)
                at[n++] = r->added_ms;
        }
    }
    for (i = 0; local ? i < NAS_ERAM_LOCAL_LINES : i < nas_frec_count(e); i++) {
        const nas_erouterec *l = NULL;
        buf *b;
        if (local) {
            l = e->eram.local_line[i];
        } else {
            const nas_frec *f = nas_frec_at(e, i);
            if (under_sector(e, f, NAS_FK_ERAM_ROUTE, sec) != NULL &&
                nas_read_erouterec(slice_make((const char *)f->val, f->len), r) == 0)
                l = r;
        }
        if (l == NULL || !line_visible(e, l->added_ms, at, n) || (b = wl_add(w, l->aid)) == NULL)
            continue;
        nas_put_eram_route_line(&b[0], l->aid, (const double(*)[2])l->pt, l->n, l->to_term);
    }
    free(r);
}

static void want_crr(nas *e, want_list *w)
{
    const char *sec = list_sector(e);
    size_t i;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *f = nas_frec_at(e, i);
        const char *label = under_sector(e, f, NAS_FK_ERAM_CRR, sec);
        nas_ecrrrec g;
        buf *b;
        if (label == NULL || nas_read_ecrrrec(slice_make((const char *)f->val, f->len), &g) != 0 ||
            (b = wl_add(w, label)) == NULL)
            continue;
        nas_put_eram_crr_group(&b[0], label, g.color, g.lat, g.lon, NAS_ENC_HUB);
    }
}

static const char *name_of_label(nas *e, const char *label)
{
    v2c_aircraft *a = nas_find_label(e, label);
    return is_pilot(a) ? acx(a)->name : label;
}

static void want_conflicts(nas *e, want_list *w)
{
    const nas_artcc *ar = art(e);
    size_t i;
    for (i = 0; ar != NULL && i < nas_frec_count(e); i++) {
        const nas_frec *f = nas_frec_at(e, i);
        char k[NAS_FREC_KEY_MAX + 1], *slash;
        buf *b;
        if (f->kind != NAS_FK_ERAM_CA || strcmp(f->fac, ar->id) != 0)
            continue;
        copy_str(k, sizeof k, f->key);
        if ((slash = strchr(k, '/')) == NULL || (b = wl_add(w, f->key)) == NULL)
            continue;
        *slash = '\0';
        nas_put_eram_conflict(&b[0], f->key, name_of_label(e, k), name_of_label(e, slash + 1));
    }
}

/* A record track as the client gets it: the track, and this sector's block. */
static void put_vtrack(nas *e, const char *label, const nas_etrkrec *r, buf *tb, buf *bb)
{
    v2c_aircraft *a = nas_find_label(e, label);
    nas_ac *x = is_pilot(a) ? acx(a) : NULL;
    nas_eram_track t;
    nas_eram_block d;
    nas_owner_buf owner, peer;
    nas_trackrec tr;
    nas_blockrec blk;
    nas_geo g = etrk_where(e, r);
    uint64_t ho = x != NULL && owned(x) ? x->trk.handoff_to : r->ho_to;
    const char *sec = own_sector(e);
    char crr[8];
    memset(&t, 0, sizeof t);
    (void)nas_trk_get(e, label, &tr);
    t.aircraft_id = r->aid;
    t.correlated = nas_plan_by_label(e, label) != NULL;
    t.status = r->mode == NAS_ETRK_FROZEN ? NAS_ETS_FROZEN : NAS_ETS_COASTING;
    nas_owner_of(e, r->owner, r->owner_label, &owner);
    t.owner = &owner.o;
    t.lat = g.lat;
    t.lon = g.lon;
    t.has_alt = r->has_alt;
    t.alt = (r->alt_ft + 50) / 100;
    if (r->mode == NAS_ETRK_COAST) {
        t.has_gs = 1;
        t.gs = r->gs_kt;
        t.has_trk = 1;
        t.trk = r->trk_deg;
    }
    t.voice = r->voice[0] == 'v' || r->voice[0] == 'V'   ? NAS_VOICE_FULL
              : r->voice[0] == 'r' || r->voice[0] == 'R' ? NAS_VOICE_RECEIVE
              : r->voice[0] == 't' || r->voice[0] == 'T' ? NAS_VOICE_TEXT
                                                         : NAS_VOICE_UNKNOWN;
    if (ho != 0) {
        nas_owner_of(e, ho, NULL, &peer);
        t.handoff_peer = &peer.o;
    }
    t.has_cera = tr.cera >= 0;
    t.cera = tr.cera;
    t.has_local = tr.local >= 0;
    t.local = tr.local;
    t.has_proc = tr.proc >= 0;
    t.proc = tr.proc;
    if (r->temp_alt >= 0) {
        t.has_interim = 1;
        t.interim = r->temp_alt;
    }
    t.scratchpad = tr.text[0] ? tr.text : NULL;
    t.heading = tr.heading[0] ? tr.heading : NULL;
    t.speed = tr.speed[0] ? tr.speed : NULL;
    nas_put_eram_track(tb, &t, NAS_ENC_HUB);
    if (sec != NULL)
        blk_get(e, sec, label, &blk);
    else
        nas_blockrec_init(&blk);
    memset(&d, 0, sizeof d);
    d.id = r->aid;
    d.aircraft_id = r->aid;
    d.format = nas_mine(e, r->owner, 0) || (ho != 0 && nas_mine(e, ho, 0)) || blk.po_held ||
                       (blk.fdb_owner != 0 && blk.fdb_owner == r->owner)
                   ? NAS_EDB_FDB
                   : NAS_EDB_PAIRED_LDB;
    d.leader = blk.leader > 0 ? blk.leader : NAS_ERAM_LEADER_DEFAULT;
    d.length = blk.length >= 0 ? blk.length : NAS_ERAM_LENGTH_DEFAULT;
    d.suppress_4th = blk.hsf_off;
    d.dwell = blk.dwell;
    d.halo = blk.halo;
    d.crr = d.format == NAS_EDB_FDB ? crr_of(e, r->aid, crr) : NULL;
    nas_put_eram_block(bb, &d, NAS_ENC_HUB);
}

static void want_vtracks(nas *e, want_list *w)
{
    const nas_artcc *ar = art(e);
    size_t i;
    for (i = 0; ar != NULL && i < nas_frec_count(e); i++) {
        const nas_frec *f = nas_frec_at(e, i);
        nas_etrkrec r;
        buf *b;
        if (f->kind != NAS_FK_ERAM_TRK || strcmp(f->fac, ar->id) != 0 ||
            nas_read_etrkrec(slice_make((const char *)f->val, f->len), &r) != 0 || (b = wl_add(w, r.aid)) == NULL)
            continue;
        put_vtrack(e, f->key, &r, &b[0], &b[1]);
    }
}

/* A record track's id gone from the list that a target in view has now. */
static int served_live(nas *e, const char *id)
{
    v2c_aircraft *a = nas_find_name(e, id);
    return is_pilot(a) && (client_has(e, acx(a), K_TRK) || client_has(e, acx(a), K_BLK));
}

enum { L_LINES, L_CRR, L_CONFLICTS, L_VTRACKS };

static void sync_list_kind(nas *e, int which)
{
    static const char *const CATS[4][2] = {{"EramRouteLines", NULL},
                                           {"EramCrrGroups", NULL},
                                           {"EramShortTermConflicts", NULL},
                                           {"EramTracks", "EramDataBlocks"}};
    static const char *const RECVS[4][2] = {{"ReceiveEramRouteLines", NULL},
                                            {"ReceiveEramCrrGroups", NULL},
                                            {"ReceiveEramShortTermConflicts", NULL},
                                            {"ReceiveEramTracks", "ReceiveEramDataBlocks"}};
    static const char *const DELS[4][2] = {{"DeleteEramRouteLines", NULL},
                                           {"DeleteEramCrrGroups", NULL},
                                           {"DeleteEramShortTermConflicts", NULL},
                                           {"DeleteEramTracks", "DeleteEramDataBlocks"}};
    nas_eram_shown *sh = which == L_LINES ? &e->eram.lines
                         : which == L_CRR ? &e->eram.crr
                         : which == L_CONFLICTS ? &e->eram.conflicts
                                                : &e->eram.vtracks;
    want_list *w = malloc(sizeof *w);
    if (w == NULL || e->c == NULL) {
        free(w);
        return;
    }
    wl_init(w);
    switch (which) {
    case L_LINES: want_lines(e, w); break;
    case L_CRR: want_crr(e, w); break;
    case L_CONFLICTS: want_conflicts(e, w); break;
    default: want_vtracks(e, w); break;
    }
    list_sync(e, sh, CATS[which], RECVS[which], DELS[which], w, which == L_VTRACKS ? served_live : NULL);
    wl_free(w);
    free(w);
}

static void sync_lists(nas *e)
{
    int i;
    for (i = L_LINES; i <= L_VTRACKS; i++)
        sync_list_kind(e, i);
}

/* After a Subscribe: the whole list again. */
static void push_list(nas *e, nas_conn *c, int which)
{
    nas_eram_shown *sh = which == L_LINES ? &e->eram.lines
                         : which == L_CRR ? &e->eram.crr
                         : which == L_CONFLICTS ? &e->eram.conflicts
                                                : &e->eram.vtracks;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner || e->c == NULL)
        return;
    memset(sh, 0, sizeof *sh);
    sync_list_kind(e, which);
}

void nas_eram_push_lines(nas *e, nas_conn *c, const nas_topic *t)
{
    (void)t;
    push_list(e, c, L_LINES);
}

void nas_eram_push_crr(nas *e, nas_conn *c, const nas_topic *t)
{
    (void)t;
    push_list(e, c, L_CRR);
}

static void push_vtracks(nas *e, nas_conn *c) { push_list(e, c, L_VTRACKS); }

void nas_eram_push_conflicts(nas *e, nas_conn *c, const nas_topic *t)
{
    (void)t;
    push_list(e, c, L_CONFLICTS);
}

static void reset_hist(void *ctx, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    (void)ctx;
    if (x != NULL)
        x->eram.nhist = 0;
}

void nas_eram_push_histories(nas *e, nas_conn *c, const nas_topic *t)
{
    (void)t;
    /* The client starts empty; entries come with the next sweeps. */
    if (c == e->owner && e->c != NULL)
        v2c_each(e->c, reset_hist, NULL);
}

/* A sector's configuration: the display's own (an observer's, an inactive
 * one's) for its sector, else the sector's record, else the defaults. */
static void sector_config(nas *e, const char *sector, nas_sectorrec *r)
{
    const nas_artcc *a = art(e);
    const nas_frec *f;
    memset(r, 0, sizeof *r);
    r->crr_color = NAS_CRR_WHITE;
    if (e->eram.have_local && own_sector(e) != NULL && strcmp(sector, own_sector(e)) == 0) {
        r->vector_minutes = e->eram.vector_minutes;
        r->crr_color = e->eram.crr_color;
        return;
    }
    f = a != NULL && sector[0] ? nas_frec_get(e, a->id, NAS_FK_ERAM_SECTOR, sector) : NULL;
    if (f == NULL || nas_read_sectorrec(slice_make((const char *)f->val, f->len), r) != 0) {
        memset(r, 0, sizeof *r);
        r->crr_color = NAS_CRR_WHITE;
    }
}

static void send_config(nas *e, nas_conn *c, const nas_topic *t)
{
    nas_sectorrec r;
    buf *b = nas_call(c, "ReceiveEramSectorConfiguration", 2);
    nas_topic_put(b, t);
    sector_config(e, t->has_sector ? t->sector : (own_sector(e) ? own_sector(e) : ""), &r);
    nas_put_eram_sector_config(b, r.vector_minutes, r.crr_color, NAS_ENC_HUB);
    nas_call_send(c);
}

static void resend_config(nas *e, const char *sector)
{
    nas_conn *c = e->owner;
    size_t i;
    if (!ready(e))
        return;
    for (i = 0; i < c->nsubs; i++) {
        const nas_topic *t = &c->subs[i];
        if (strcmp(t->category, CAT_CONFIG) == 0 &&
            (sector == NULL || strcmp(t->has_sector ? t->sector : (own_sector(e) ? own_sector(e) : ""), sector) == 0))
            send_config(e, c, t);
    }
}

void nas_eram_push_config(nas *e, nas_conn *c, const nas_topic *t)
{
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner)
        return;
    send_config(e, c, t);
}

void nas_eram_reset(nas *e)
{
    size_t i;
    e->eram.next_sweep = 0;
    e->eram.next_auto = 0;
    e->eram.next_ca = 0;
    e->eram.have_local = 0;
    e->eram.have_ql = 0;
    memset(&e->eram.lines, 0, sizeof e->eram.lines);
    memset(&e->eram.crr, 0, sizeof e->eram.crr);
    memset(&e->eram.conflicts, 0, sizeof e->eram.conflicts);
    memset(&e->eram.vtracks, 0, sizeof e->eram.vtracks);
    for (i = 0; i < NAS_ERAM_LOCAL_LINES; i++) {
        free(e->eram.local_line[i]);
        e->eram.local_line[i] = NULL;
    }
    e->eram.nexrad_sent = 0;
}

/* ---- the sweep ---------------------------------------------------------------------------------- */

typedef struct {
    nas *e;
    nas_conn *c;
    buf dgram;
    buf dels;         /* expired history entry ids, as MessagePack strings */
    uint32_t ndels;
    int hist;         /* histories are subscribed (and UDP registered) */
} sweep_ctx;

static void udp_send(sweep_ctx *s)
{
    udp_msg m;
    if (s->dgram.err)
        return;
    memset(&m, 0, sizeof m);
    m.buf = (uint8_t *)s->dgram.p;
    m.cap = m.len = s->dgram.len;
    m.addr = s->c->udp;
    (void)udp_send_batch(&s->e->udp, &m, 1);
}

static void udp_head(sweep_ctx *s, const nas_topic *t, int cat, int entity)
{
    buf_reset(&s->dgram);
    nas_put_udp_entity_head(&s->dgram, cat, t->facility, t->has_subset, t->subset, t->has_sector ? t->sector : NULL,
                            entity);
}

static void history_entry(sweep_ctx *s, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    nas_conn *c = s->c;
    nas_eram_hist h;
    char id[48], seq[12];
    size_t i;
    x->eram.hist_seq++;
    (void)nas_dec(seq, sizeof seq, (long long)x->eram.hist_seq, 0);
    nas_cat(id, sizeof id, x->id, "-", seq, (const char *)NULL);
    memset(&h, 0, sizeof h);
    h.id = id;
    h.aircraft_id = x->name;
    h.at_s = nas_unix_s(s->e) - (long long)(NAS_ERAM_SWEEP_US / 1000000u);
    h.has_beacon = x->eram.last_beacon >= 0;
    h.beacon = x->eram.last_beacon;
    h.lat = x->eram.last_lat;
    h.lon = x->eram.last_lon;
    h.has_alt = x->eram.last_alt >= 0;
    h.alt = x->eram.last_alt;
    h.symbol = x->eram.last_symbol;
    for (i = 0; i < c->nsubs; i++) {
        if (strcmp(c->subs[i].category, CAT_HIST) != 0)
            continue;
        udp_head(s, &c->subs[i], NAS_TOPIC_ERAM_HISTORIES, NAS_ENTITY_ERAM_HISTORY);
        nas_put_eram_hist(&s->dgram, &h, NAS_ENC_UDP);
        udp_send(s);
    }
    if (x->eram.nhist == NAS_ERAM_HIST) {
        char old[48];
        (void)nas_dec(seq, sizeof seq, (long long)x->eram.hist[NAS_ERAM_HIST - 1u], 0);
        nas_cat(old, sizeof old, x->id, "-", seq, (const char *)NULL);
        mp_str(&s->dels, old);
        s->ndels++;
        x->eram.nhist--;
    }
    memmove(&x->eram.hist[1], &x->eram.hist[0], sizeof x->eram.hist[0] * x->eram.nhist);
    x->eram.hist[0] = x->eram.hist_seq;
    x->eram.nhist++;
}

static void refresh_udp(sweep_ctx *s, v2c_aircraft *a, int k)
{
    nas_conn *c = s->c;
    size_t i;
    if (!client_has(s->e, acx(a), k) || !wants(s->e, a, k))
        return;
    for (i = 0; i < c->nsubs; i++) {
        if (strcmp(c->subs[i].category, CAT[k]) != 0)
            continue;
        udp_head(s, &c->subs[i], k == K_TGT ? NAS_TOPIC_ERAM_TARGETS : NAS_TOPIC_ERAM_TRACKS,
                 k == K_TGT ? NAS_ENTITY_ERAM_TARGET : NAS_ENTITY_ERAM_TRACK);
        if (put_kind(s->e, a, k, &s->dgram, NAS_ENC_UDP) == 0)
            udp_send(s);
    }
}

static void sweep_one(void *ctx, v2c_aircraft *a)
{
    sweep_ctx *s = ctx;
    nas *e = s->e;
    nas_ac *x = acx(a);
    sample sm;
    int changed = 0;
    if (!is_pilot(a) || take_sample(e, a, &sm) != 0)
        return;
    if (x->eram.recent_shown && client_has(e, x, K_TRK)) {
        nas_trackrec r;
        (void)nas_trk_get(e, a->label, &r);
        changed = recent_peer(e, x, &r) == 0; /* its time is up */
    }
    changed |= update_reached(e, a);
    if (s->hist && x->eram.have_last)
        history_entry(s, a);
    x->eram.have_last = 1;
    x->eram.last_lat = sm.lat;
    x->eram.last_lon = sm.lon;
    x->eram.last_alt = sm.has_alt ? sm.alt : -1;
    x->eram.last_beacon = sm.has_beacon ? sm.beacon : -1;
    x->eram.last_symbol = sm.symbol;
    if (s->c->udp_ok) {
        refresh_udp(s, a, K_TGT);
        if (!changed)
            refresh_udp(s, a, K_TRK);
    }
    if (changed)
        push_one(e, a, K_TRK);
    if (client_has(e, x, K_BLK) && x->eram.fmt != (uint8_t)(block_format(e, a) + 1))
        push_one(e, a, K_BLK);
}

static void sweep(nas *e)
{
    nas_conn *c = e->owner;
    sweep_ctx s;
    size_t i;
    if (!ready(e))
        return;
    memset(&s, 0, sizeof s);
    s.e = e;
    s.c = c;
    s.hist = c->udp_ok && has_sub(c, CAT_HIST);
    buf_init(&s.dgram, 1400);
    buf_init(&s.dels, 4096);
    v2c_each(e->c, sweep_one, &s);
    sync_list_kind(e, L_VTRACKS); /* coasting tracks move */
    if (!c->udp_ok)
        for (i = 0; i < c->nsubs; i++) {
            if (strcmp(c->subs[i].category, CAT[K_TGT]) == 0)
                send_all(e, c, &c->subs[i], K_TGT, 0);
            else if (strcmp(c->subs[i].category, CAT[K_TRK]) == 0)
                send_all(e, c, &c->subs[i], K_TRK, 0);
        }
    if (s.ndels > 0 && !s.dels.err)
        for (i = 0; i < c->nsubs; i++) {
            buf *b;
            if (strcmp(c->subs[i].category, CAT_HIST) != 0)
                continue;
            b = nas_call(c, "DeleteEramTargetHistoryEntries", 2);
            nas_topic_put(b, &c->subs[i]);
            mp_array(b, s.ndels);
            buf_put(b, s.dels.p, s.dels.len);
            nas_call_send(c);
        }
    buf_free(&s.dgram);
    buf_free(&s.dels);
}

static void auto_pass(nas *e);

static uint64_t v_poll(nas *e, uint64_t now)
{
    if (e->c == NULL)
        return UINT64_MAX;
    if (e->eram.next_auto == 0 || now >= e->eram.next_auto) {
        e->now = now;
        if (e->eram.next_auto != 0)
            auto_pass(e);
        e->eram.next_auto = now + NAS_ERAM_AUTO_US;
    }
    if (e->eram.next_sweep == 0 || now >= e->eram.next_sweep) {
        e->now = now;
        if (e->eram.next_sweep != 0)
            sweep(e);
        e->eram.next_sweep = now + NAS_ERAM_SWEEP_US;
    }
    return e->eram.next_sweep < e->eram.next_auto ? e->eram.next_sweep : e->eram.next_auto;
}

/* ---- the view ------------------------------------------------------------------------------------ */

static void init_ac(nas_ac *x)
{
    if (x->eram.init)
        return;
    x->eram.init = 1;
    x->eram.o_leader = x->eram.o_length = -1;
    x->eram.last_alt = x->eram.last_beacon = -1;
}

static void v_bind(nas *e, v2c_aircraft *a)
{
    if (!is_pilot(a))
        return;
    init_ac(acx(a));
    if (a->have_state)
        push_all_kinds(e, a);
}

static void coast_begin(nas *e, v2c_aircraft *a);

static void v_unbind(nas *e, v2c_aircraft *a)
{
    if (!is_pilot(a))
        return;
    coast_begin(e, a);
    forget(e, a);
}

static void v_state(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    int k;
    if (!is_pilot(a))
        return;
    init_ac(x);
    /* the first state: the client gets them now */
    for (k = 0; k < K_N; k++)
        if (!client_has(e, x, k) && wants(e, a, k))
            push_one(e, a, k);
}

static void v_track(nas *e, v2c_aircraft *a, const nas_track *before)
{
    nas_ac *x = acx(a);
    if (!is_pilot(a))
        return;
    init_ac(x);
    /* a point-out to this sector: its block stays full until QP <FLID> */
    if (may_share(e) && x->have_track) {
        uint8_t i, j;
        for (i = 0; i < x->trk.npo; i++) {
            int seen = 0;
            if (!nas_mine(e, x->trk.po[i].to, 0) || x->trk.po[i].status != V2_PO_PENDING)
                continue;
            for (j = 0; j < before->npo && !seen; j++)
                seen = before->po[j].from == x->trk.po[i].from && before->po[j].to == x->trk.po[i].to;
            if (!seen) {
                nas_blockrec r;
                blk_get(e, own_sector(e), a->label, &r);
                if (!r.po_held) {
                    r.po_held = 1;
                    (void)blk_put(e, a, &r);
                }
                break;
            }
        }
    }
    (void)update_reached(e, a);
    push_one(e, a, K_TRK);
    push_one(e, a, K_BLK);
    if (has_etrk(e, a))
        sync_list_kind(e, L_VTRACKS);
}

static void v_plan(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    if (!is_pilot(a) || !a->have_state)
        return;
    (void)update_reached(e, a);
    if (client_has(e, x, K_TGT))
        push_one(e, a, K_TGT); /* the symbol: correlated now */
    push_one(e, a, K_TRK);
    push_one(e, a, K_BLK);
}

static void resend(void *ctx, v2c_aircraft *a)
{
    nas *e = ctx;
    nas_ac *x = acx(a);
    if (!is_pilot(a))
        return;
    if (client_has(e, x, K_TRK))
        push_one(e, a, K_TRK);
    if (client_has(e, x, K_BLK))
        push_one(e, a, K_BLK);
}

/* The position or session changed: sectors and formats with it. */
static void sync_lists(nas *e);

static void v_session(nas *e)
{
    if (!ready(e))
        return;
    v2c_each(e->c, resend, e);
    sync_lists(e);
}

const nas_view_hooks nas_eram_view = {v_bind, v_unbind, v_state, v_track, v_plan, NULL, v_session, v_poll};

/* ---- messages ----------------------------------------------------------------------------------- */

typedef struct {
    nas *e;
    nas_eram_cmd cmd;
    v2c_aircraft *a;
    nas_ac *x;
    uint64_t me;
    char what[64];         /* the accept line */
    char response[1100];   /* the response area ("" none) */
} msg_ctx;

typedef struct {
    const char *flid;
    int kind;              /* 0 computer id, 1 assigned code, 2 squawk, 3 callsign */
    uint16_t code;
    v2c_aircraft *found;
} flid_ctx;

static void flid_one(void *ctx, v2c_aircraft *a)
{
    flid_ctx *f = ctx;
    nas_ac *x = acx(a);
    if (f->found != NULL || !is_pilot(a))
        return;
    switch (f->kind) {
    case 0:
        if (x->fp != NULL && strcmp(x->ecid, f->flid) == 0)
            f->found = a;
        break;
    case 1:
        if (x->have_track && x->trk.beacon == f->code)
            f->found = a;
        break;
    case 2:
        if (a->have_state && a->m.disc.xpdr_code == f->code)
            f->found = a;
        break;
    default:
        if (ieq(x->name, f->flid))
            f->found = a;
        break;
    }
}

/* A flight by what was typed or picked: a computer id, a beacon code
 * (assigned, else squawked) or an aircraft id. */
static v2c_aircraft *find_flid(nas *e, const char *flid, int pick)
{
    flid_ctx f;
    size_t n = strlen(flid), i;
    int octal = n == 4;
    memset(&f, 0, sizeof f);
    f.flid = flid;
    if (e->c == NULL || n == 0)
        return NULL;
    if (pick) {
        v2c_aircraft *a = nas_find_name(e, flid);
        return is_pilot(a) ? a : NULL;
    }
    if (n == 3 && flid[0] >= '0' && flid[0] <= '9' && flid[1] >= '0' && flid[1] <= '9') {
        f.kind = 0;
        v2c_each(e->c, flid_one, &f);
        if (f.found)
            return f.found;
    }
    for (i = 0; i < n && octal; i++)
        octal = flid[i] >= '0' && flid[i] <= '7';
    if (octal) {
        f.code = (uint16_t)(((flid[0] - '0') << 9) | ((flid[1] - '0') << 6) | ((flid[2] - '0') << 3) | (flid[3] - '0'));
        f.kind = 1;
        v2c_each(e->c, flid_one, &f);
        if (f.found)
            return f.found;
        f.kind = 2;
        v2c_each(e->c, flid_one, &f);
        if (f.found)
            return f.found;
    }
    f.kind = 3;
    v2c_each(e->c, flid_one, &f);
    return f.found;
}

static void slice_str(char *out, size_t cap, slice s)
{
    size_t n = s.n < cap - 1u ? s.n : cap - 1u;
    memcpy(out, s.p, n);
    out[n] = '\0';
}

static int atoi_digits(const char *s)
{
    int v = 0;
    for (; *s >= '0' && *s <= '9' && v < 100000; s++)
        v = v * 10 + (*s - '0');
    return v;
}

static void resend_block(void *ctx, v2c_aircraft *a)
{
    nas *e = ctx;
    if (is_pilot(a) && client_has(e, acx(a), K_BLK))
        push_one(e, a, K_BLK);
}

/* Is the text a sector this ARTCC (or another loaded one) has, or a
 * STARS TCP of this ARTCC? */
static int sector_known(nas *e, const char *text)
{
    size_t i, j;
    for (i = 0; i < e->nartcc; i++) {
        const nas_artcc *a = &e->artcc[i];
        size_t nn = strlen(a->nas_id);
        int mine = art(e) == a;
        for (j = 0; j < a->npos; j++) {
            const char *sec = a->pos[j].eram_sector;
            if (!a->pos[j].has_eram)
                continue;
            if ((mine && ieq(sec, text)) || (nn > 0 && strncmp(text, a->nas_id, nn) == 0 && ieq(text + nn, sec)) ||
                (nn > 0 && ieq(text, a->nas_id)))
                return 1;
        }
        for (j = 0; mine && j < a->ntcp; j++) {
            char t[24];
            nas_tcp_text(&a->tcp[j], t);
            if (ieq(t, text))
                return 1;
        }
    }
    return 0;
}

/* The session behind a sector typed in a message. *known 0: the text names
 * no sector; *kind: NAS_HT_*. */
static uint64_t sector_session(nas *e, const char *text, int pointout, int *known, int *kind)
{
    uint64_t s;
    char up[16];
    size_t i;
    for (i = 0; text[i] && i + 1u < sizeof up; i++)
        up[i] = text[i] >= 'a' && text[i] <= 'z' ? (char)(text[i] - 32) : text[i];
    up[i] = '\0';
    s = nas_eram_handoff_target(e, up, pointout, kind);
    *known = s != 0 || sector_known(e, up);
    if (s == 0 && !pointout && (s = nas_atc_named(e, text)) != 0) {
        *known = 1;
        *kind = NAS_HT_OTHER;
    }
    return s;
}

static const char *sent(int rc) { return rc == 0 ? NULL : "NOT CONNECTED"; }

static const char *what(msg_ctx *k, const char *desc)
{
    nas_cat(k->what, sizeof k->what, desc, " ", k->x != NULL ? k->x->name : k->cmd.flid, (const char *)NULL);
    return NULL;
}

static int ours(const msg_ctx *k) { return k->x->have_track && nas_mine(k->e, k->x->trk.owner, k->a->session); }

/* A track a controller on our position owns: ours first. 0, or -1. */
static int take_from_coworker(msg_ctx *k)
{
    if (!k->x->have_track || k->x->trk.owner == k->me || !ours(k))
        return 0;
    return nas_send_atc_data(k->e, V2_ATC_INIT_TRACK, k->a->session, NULL);
}

/* Control functions: an active session, not an observer. */
static const char *gate(const msg_ctx *k)
{
    if (!k->e->active || strcmp(k->e->role, "Observer") == 0)
        return "REJECT - NOT ACTIVE";
    return NULL;
}

/* Is a session's position in another ARTCC (its record says so)? */
static int external_session(nas *e, uint64_t s)
{
    const nas_artcc *a = art(e);
    const nas_posrec *r = s != 0 ? nas_pr_of(e, s) : NULL;
    return a != NULL && r != NULL && r->npos > 0 && nas_artcc_facility(a, r->pos[0].facility) < 0;
}

/* Flights owned by another ARTCC are not edited here, even with /OK. */
static const char *not_external(const msg_ctx *k)
{
    return owned(k->x) && external_session(k->e, k->x->trk.owner) ? "EXTERNAL TRACK" : NULL;
}

/* The owner's logic check (an override skips it). */
static const char *need_own(const msg_ctx *k)
{
    const char *err = not_external(k);
    if (err != NULL)
        return err;
    if (!ours(k) && !k->cmd.ok)
        return "TRACK NOT OWNED";
    return NULL;
}

static const char *to_sector(msg_ctx *k, int pointout, uint64_t *to)
{
    int known, kind;
    *to = sector_session(k->e, k->cmd.sector, pointout, &known, &kind);
    if (!known)
        return "ILLEGAL SECTOR";
    if (*to == 0)
        return "SECTOR NOT ACTIVE";
    if (*to == k->me || nas_mine(k->e, *to, 0))
        return "OWN SECTOR";
    return NULL;
}

static const char *m_handoff(msg_ctx *k)
{
    uint64_t to;
    const char *err = to_sector(k, 0, &to);
    if (err)
        return err;
    if ((err = not_external(k)) != NULL)
        return err;
    if (!ours(k))
        return "TRACK NOT OWNED";
    if (k->x->trk.handoff_to == to)
        return what(k, "HANDOFF");
    if (take_from_coworker(k) != 0 || sent(nas_send_handoff(k->e, V2_HANDOFF_REQUEST, to, k->a->session)))
        return "NOT CONNECTED";
    return what(k, "HANDOFF");
}

/* /OK <FLID>: the track is taken (a forced handoff: field E shows K). */
static const char *m_take(msg_ctx *k)
{
    const char *err = not_external(k);
    if (err != NULL)
        return err;
    if (!owned(k->x))
        return "TRACK NOT OWNED";
    if (ours(k)) {
        if (k->x->trk.owner == k->me)
            return what(k, "NO CHANGE");
        return take_from_coworker(k) != 0 ? "NOT CONNECTED" : what(k, "TRACK TAKEN");
    }
    if (sent(nas_send_atc_data(k->e, V2_ATC_INIT_TRACK, k->a->session, NULL)))
        return "NOT CONNECTED";
    return what(k, "FORCED HANDOFF");
}

static const char *m_pick(msg_ctx *k)
{
    nas_ac *x = k->x;
    if (x->have_track && x->trk.handoff_to != 0 && (nas_mine(k->e, x->trk.handoff_to, 0) || ours(k)) && gate(k))
        return gate(k);
    if (x->have_track && nas_mine(k->e, x->trk.handoff_to, 0) && x->trk.owner != 0) {
        if (sent(nas_send_handoff(k->e, V2_HANDOFF_ACCEPT, x->trk.owner, k->a->session)))
            return "NOT CONNECTED";
        return what(k, "HANDOFF ACCEPTED");
    }
    if (ours(k) && x->trk.handoff_to != 0) {
        if (sent(nas_send_handoff(k->e, V2_HANDOFF_CANCEL, x->trk.handoff_to, k->a->session)))
            return "NOT CONNECTED";
        return what(k, "HANDOFF RECALLED");
    }
    if (k->cmd.ok)
        return gate(k) != NULL ? gate(k) : m_take(k);
    if (owned(x) && x->fp != NULL && !ours(k)) {
        nas_blockrec r;
        blk_begin(k->e, k->a, &r);
        if (r.po_held)
            return "USE QP"; /* a point-out made it full: QP <FLID> returns it */
        r.fdb_owner = r.fdb_owner != 0 && r.fdb_owner == x->trk.owner ? 0 : x->trk.owner;
        if (blk_end(k->e, k->a, &r) != 0)
            return "NOT CONNECTED";
        push_one(k->e, k->a, K_BLK);
        return what(k, r.fdb_owner ? "FDB" : "LDB");
    }
    return what(k, "NO CHANGE");
}

static void feet(char *out, size_t cap, int hundreds) { (void)nas_dec(out, cap, (long long)hundreds * 100, 0); }

/* An assigned altitude as the plan keeps it: "FL350", "5000", "VFR",
 * "VFR/055", "OTP", "OTP/105", "200B250". */
static void plan_alt_text(const nas_eram_cmd *c, char *out, size_t cap)
{
    char h[4], l[4];
    (void)nas_dec(h, sizeof h, c->alt, 3);
    switch (c->alt_kind) {
    case NAS_EA_VFR:
    case NAS_EA_OTP:
        nas_cat(out, cap, c->alt_kind == NAS_EA_VFR ? "VFR" : "OTP", c->has_alt ? "/" : "", c->has_alt ? h : "",
                (const char *)NULL);
        return;
    case NAS_EA_BLOCK:
        (void)nas_dec(l, sizeof l, c->low, 3);
        nas_cat(out, cap, l, "B", h, (const char *)NULL);
        return;
    default:
        if (c->alt >= 180)
            nas_cat(out, cap, "FL", h, (const char *)NULL);
        else
            feet(out, cap, c->alt);
    }
}

static const char *m_assigned(msg_ctx *k)
{
    char ft[12] = "", alt[16];
    const char *err = not_external(k);
    if (err != NULL)
        return err;
    if (k->x->fp == NULL)
        return "NO FLIGHT PLAN";
    plan_alt_text(&k->cmd, alt, sizeof alt);
    if (k->cmd.has_alt)
        feet(ft, sizeof ft, k->cmd.alt); /* a block: its ceiling */
    if (nas_amend_altitude(k->e, k->a, alt) != 0)
        return "AMENDMENT REJECTED";
    if (ft[0] && sent(nas_send_atc_data(k->e, V2_ATC_FINAL_ALT, k->a->session, ft)))
        return "NOT CONNECTED";
    return what(k, "ASSIGNED ALT");
}

/* Change the target's shared NAS data. */
enum { T_LOCAL, T_PROC, T_CERA };

static int trk_set(msg_ctx *k, int which, int16_t v)
{
    nas_trackrec r;
    (void)nas_trk_get(k->e, k->a->label, &r);
    if (which == T_LOCAL)
        r.local = v;
    else if (which == T_PROC)
        r.proc = v;
    else
        r.cera = v;
    if (nas_trk_put(k->e, k->a->label, k->a->session, &r) != 0)
        return -1;
    push_one(k->e, k->a, K_TRK);
    return 0;
}

static int temp_alt(msg_ctx *k, int hundreds)
{
    char ft[12] = "";
    if (hundreds > 0)
        feet(ft, sizeof ft, hundreds);
    if (hundreds <= 0 && !(k->x->have_track && k->x->trk.temp_alt > 0))
        return 0;
    return nas_send_atc_data(k->e, V2_ATC_TEMP_ALT, k->a->session, ft);
}

/* QQ: an interim altitude (R: and the reported altitude), a local interim
 * (L), a procedure altitude (P: never with an interim one); none clears. */
static const char *m_interim(msg_ctx *k)
{
    nas_trackrec r;
    const char *err = need_own(k);
    if (err != NULL)
        return err;
    (void)nas_trk_get(k->e, k->a->label, &r);
    switch (k->cmd.alt_kind) {
    case NAS_EA_LOCAL:
        if (trk_set(k, T_LOCAL, (int16_t)(k->cmd.has_alt ? k->cmd.alt : -1)) != 0)
            return "NOT CONNECTED";
        return what(k, "LOCAL INTERIM ALT");
    case NAS_EA_PROC:
        if (temp_alt(k, 0) != 0 || trk_set(k, T_PROC, (int16_t)k->cmd.alt) != 0)
            return "NOT CONNECTED";
        return what(k, "PROCEDURE ALT");
    default:
        if (!k->cmd.has_alt) { /* QQ <FLID>: interim and procedure go */
            if (temp_alt(k, 0) != 0 || (r.proc >= 0 && trk_set(k, T_PROC, -1) != 0))
                return "NOT CONNECTED";
            return what(k, "INTERIM ALT DELETED");
        }
        if ((r.proc >= 0 && trk_set(k, T_PROC, -1) != 0) || temp_alt(k, k->cmd.alt) != 0)
            return "NOT CONNECTED";
        if (k->cmd.with_cera && trk_set(k, T_CERA, (int16_t)k->cmd.alt) != 0)
            return "NOT CONNECTED";
        return what(k, "INTERIM ALT");
    }
}

static const char *m_reported(msg_ctx *k)
{
    const char *err = not_external(k);
    if (err != NULL)
        return err;
    if (trk_set(k, T_CERA, (int16_t)(k->cmd.has_alt ? k->cmd.alt : -1)) != 0)
        return "NOT CONNECTED";
    return what(k, "REPORTED ALT");
}

static const char *m_leader(msg_ctx *k)
{
    nas_blockrec r;
    blk_begin(k->e, k->a, &r);
    if (k->cmd.leader > 0)
        r.leader = (int8_t)k->cmd.leader;
    if (k->cmd.length >= 0)
        r.length = (int8_t)k->cmd.length;
    if (blk_end(k->e, k->a, &r) != 0)
        return "NOT CONNECTED";
    push_one(k->e, k->a, K_BLK);
    return what(k, "LEADER");
}

/* The fourth line: kept in the target's NAS_TRACK, and the latest item put
 * on the shared scratchpad in the forms other controllers' clients use
 * (what was there before comes back when the item is deleted). */
static int hsf_set(msg_ctx *k, nas_trackrec *r, const char *wire)
{
    nas_eram_hsf h;
    const char *cur = k->x->have_track ? k->x->trk.scratchpad : "";
    copy_str(h.heading, sizeof h.heading, r->heading);
    copy_str(h.speed, sizeof h.speed, r->speed);
    copy_str(h.text, sizeof h.text, r->text);
    nas_eram_hsf_apply(&h, "", wire);
    copy_str(r->heading, sizeof r->heading, h.heading);
    copy_str(r->speed, sizeof r->speed, h.speed);
    copy_str(r->text, sizeof r->text, h.text);
    if (r->pad[0] == '\0' || strcmp(cur, r->pad) != 0)
        copy_str(r->pad_under, sizeof r->pad_under, cur);
    copy_str(r->pad, sizeof r->pad, wire);
    return 0;
}

static int hsf_delete(msg_ctx *k, nas_trackrec *r, int cls, int *restore)
{
    const char *cur = k->x->have_track ? k->x->trk.scratchpad : "";
    if (cls == NAS_HSF_HEADING)
        r->heading[0] = '\0';
    else if (cls == NAS_HSF_SPEED)
        r->speed[0] = '\0';
    else
        r->text[0] = '\0';
    /* the scratchpad holds the item: what it held before comes back */
    if (cur[0] && strcmp(cur, r->pad) == 0 && nas_eram_hsf_class(cur, NULL, 0) == cls)
        *restore = 1;
    return 0;
}

static const char *m_hsf(msg_ctx *k)
{
    nas_trackrec r;
    char wire[66] = "";
    int restore = 0, set = 0;
    const char *cur = k->x->have_track ? k->x->trk.scratchpad : "";
    (void)nas_trk_get(k->e, k->a->label, &r);
    if (k->cmd.set_heading > 0) {
        (void)hsf_set(k, &r, k->cmd.heading);
        copy_str(wire, sizeof wire, k->cmd.heading);
        set = 1;
    } else if (k->cmd.set_heading < 0) {
        (void)hsf_delete(k, &r, NAS_HSF_HEADING, &restore);
    }
    if (k->cmd.set_speed > 0) {
        char sw[12];
        nas_eram_speed_wire(k->cmd.speed, sw, sizeof sw);
        (void)hsf_set(k, &r, sw);
        copy_str(wire, sizeof wire, sw);
        set = 1;
    } else if (k->cmd.set_speed < 0) {
        (void)hsf_delete(k, &r, NAS_HSF_SPEED, &restore);
    }
    if (k->cmd.set_text > 0) {
        (void)hsf_set(k, &r, k->cmd.text);
        copy_str(wire, sizeof wire, k->cmd.text);
        set = 1;
    } else if (k->cmd.set_text < 0) {
        (void)hsf_delete(k, &r, NAS_HSF_TEXT, &restore);
    }
    if (!set && restore)
        copy_str(wire, sizeof wire, r.pad_under);
    if (nas_trk_put(k->e, k->a->label, k->a->session, &r) != 0)
        return "NOT CONNECTED";
    if ((set || restore) && strcmp(cur, wire) != 0 &&
        nas_send_atc_data(k->e, V2_ATC_SCRATCHPAD, k->a->session, wire) != 0)
        return "NOT CONNECTED";
    push_one(k->e, k->a, K_TRK);
    return what(k, "HSF DATA");
}

static const char *m_hsf_toggle(msg_ctx *k)
{
    nas_blockrec r;
    blk_begin(k->e, k->a, &r);
    r.hsf_off = !r.hsf_off;
    if (blk_end(k->e, k->a, &r) != 0)
        return "NOT CONNECTED";
    push_one(k->e, k->a, K_BLK);
    return what(k, "4TH LINE");
}

static const char *m_pointout(msg_ctx *k)
{
    uint64_t to;
    const char *err = to_sector(k, 1, &to);
    if (err)
        return err;
    if (!owned(k->x))
        return "TRACK NOT OWNED";
    if (sent(nas_send_pointout(k->e, to, k->a->session)))
        return "NOT CONNECTED";
    return what(k, "POINT OUT");
}

static const v2_track_po *po_by_id(const nas_ac *x, const char *id)
{
    uint8_t i;
    for (i = 0; x->have_track && i < x->trk.npo; i++) {
        char have[33];
        po_id(have, &x->trk.po[i]);
        if (strcmp(have, id) == 0)
            return &x->trk.po[i];
    }
    return NULL;
}

/* QP A [<sector>] <FLID>: the point-out to this sector (from that sector). */
static const char *m_po_ack(msg_ctx *k)
{
    const v2_track_po *po = NULL;
    uint64_t from = 0;
    uint8_t i;
    if (k->cmd.po_id[0])
        po = po_by_id(k->x, k->cmd.po_id);
    if (po == NULL && k->cmd.sector[0]) {
        int known, kind;
        from = sector_session(k->e, k->cmd.sector, 1, &known, &kind);
        if (!known)
            return "ILLEGAL SECTOR";
        if (from == 0)
            return "SECTOR NOT ACTIVE";
    }
    for (i = k->x->have_track ? k->x->trk.npo : 0; po == NULL && i-- > 0;) {
        const v2_track_po *p = &k->x->trk.po[i];
        if (nas_mine(k->e, p->to, 0) && p->status == V2_PO_PENDING && (from == 0 || p->from == from))
            po = p;
    }
    if (po == NULL || !nas_mine(k->e, po->to, 0))
        return "NO POINT OUT";
    if (po->status != V2_PO_ACCEPTED &&
        sent(nas_send_atc_data_to(k->e, V2_ATC_POINTOUT_ACCEPT, po->from, k->a->session, NULL)))
        return "NOT CONNECTED";
    return what(k, "POINT OUT ACK");
}

/* QP <FLID>: a block a point-out made full is limited again. */
static const char *m_po_ldb(msg_ctx *k)
{
    nas_blockrec r;
    blk_begin(k->e, k->a, &r);
    if (!r.po_held && !(owned(k->x) && r.fdb_owner == k->x->trk.owner))
        return "NO POINT OUT";
    r.po_held = 0;
    r.fdb_owner = 0;
    if (blk_end(k->e, k->a, &r) != 0)
        return "NOT CONNECTED";
    push_one(k->e, k->a, K_BLK);
    return what(k, "LDB");
}

/* QP J|T <FLID>: the 5 nm halo, or the 3 nm one where reduced separation
 * applies. */
static const char *m_halo(msg_ctx *k)
{
    nas_blockrec r;
    sample sm;
    if (k->cmd.halo == NAS_HALO_REDUCED) {
        const nas_artcc *a = art(k->e);
        if (take_sample(k->e, k->a, &sm) != 0 || !sm.has_alt || a == NULL ||
            !nas_eram_reduced(a->asr, a->nasr, sm.lat, sm.lon, sm.alt * 100))
            return "NOT ELIGIBLE";
    }
    blk_get(k->e, own_sector(k->e) ? own_sector(k->e) : "", k->a->label, &r);
    r.halo = r.halo == (uint8_t)k->cmd.halo ? NAS_HALO_NONE : (uint8_t)k->cmd.halo;
    if (!may_share(k->e))
        return "REJECT - NOT ACTIVE";
    if (blk_put(k->e, k->a, &r) != 0)
        return "NOT CONNECTED";
    push_one(k->e, k->a, K_BLK);
    return what(k, r.halo ? "HALO" : "HALO DELETED");
}

/* A location typed or picked: a point. 0, or -1. */
static int where_of(nas *e, const nas_eram_where *w, nas_geo *g, v2c_aircraft **track)
{
    if (track != NULL)
        *track = NULL;
    if (w->kind == NAS_EW_POINT) {
        g->lat = w->lat;
        g->lon = w->lon;
        return 0;
    }
    if (w->kind == NAS_EW_TRACK) {
        v2c_aircraft *a = nas_find_name(e, w->text);
        sample s;
        if (!is_pilot(a) || take_sample(e, a, &s) != 0) {
            nas_etrkrec r;
            if (is_pilot(a) && etrk_get(e, a->label, &r)) {
                *g = etrk_where(e, &r);
                return 0;
            }
            g->lat = w->lat;
            g->lon = w->lon;
            return w->lat != 0.0 || w->lon != 0.0 ? 0 : -1;
        }
        g->lat = s.lat;
        g->lon = s.lon;
        if (track != NULL)
            *track = a;
        return 0;
    }
    return nas_rt_location(&e->nav, w->text, NULL, year_now(e), g);
}

/* A record track by a flight id typed or picked (its key, or NULL). */
static const char *etrk_by_flid(nas *e, const char *flid, nas_etrkrec *out)
{
    const nas_artcc *a = art(e);
    size_t i;
    for (i = 0; a != NULL && i < nas_frec_count(e); i++) {
        const nas_frec *f = nas_frec_at(e, i);
        if (f->kind != NAS_FK_ERAM_TRK || strcmp(f->fac, a->id) != 0 ||
            nas_read_etrkrec(slice_make((const char *)f->val, f->len), out) != 0)
            continue;
        if (ieq(out->aid, flid) || ieq(f->key, flid) || strcmp(nas_cid_of(e, f->key), flid) == 0)
            return f->key;
    }
    return NULL;
}

static void etrk_from(nas *e, v2c_aircraft *a, int mode, nas_geo g, nas_etrkrec *r)
{
    nas_ac *x = acx(a);
    sample s;
    memset(r, 0, sizeof *r);
    r->mode = (uint8_t)mode;
    copy_str(r->aid, sizeof r->aid, x->name);
    r->lat = g.lat;
    r->lon = g.lon;
    r->temp_alt = -1;
    r->code = V2_CODE_NONE;
    if (take_sample(e, a, &s) == 0 && s.has_alt) {
        r->has_alt = 1;
        r->alt_ft = s.alt * 100;
    }
    r->start_ms = nas_net_ms(e);
    if (x->have_track) {
        r->code = x->trk.beacon;
        if (x->trk.temp_alt > 0)
            r->temp_alt = (int16_t)((x->trk.temp_alt + 50u) / 100u);
        copy_str(r->voice, sizeof r->voice, x->trk.voice);
    }
}

/* QT [<location>] <ACID>: the track starts. It associates with the target
 * when there is no location or it is near the target and the plan is
 * active; else it starts where it was put, unassociated. A frozen track
 * starts again (it is unfrozen). */
static const char *m_track_start(msg_ctx *k)
{
    nas_etrkrec r;
    int have_rec = etrk_get(k->e, k->a->label, &r);
    if (owned(k->x) && !ours(k) && !(have_rec && r.mode == NAS_ETRK_FROZEN && nas_mine(k->e, r.owner, 0)))
        return not_external(k) != NULL ? not_external(k) : "TRACK OWNED";
    if (k->cmd.nwhere > 0) {
        nas_geo g;
        sample s;
        v2_msg m;
        char dep[9] = "";
        int active;
        if (where_of(k->e, &k->cmd.where[0], &g, NULL) != 0)
            return "FORMAT";
        if (decode_plan(k->x, &m) == 0)
            slice_str(dep, sizeof dep, m.u.fp.plan.dep);
        active = k->x->fp != NULL && nas_plan_activated(k->e, k->a, k->a->label, dep);
        if (take_sample(k->e, k->a, &s) != 0 || !active ||
            nas_rt_dist(g.lat, g.lon, s.lat, s.lon) > NAS_ERAM_NEAR_NM) {
            /* unassociated, where it was put */
            nas_etrkrec u;
            etrk_from(k->e, k->a, NAS_ETRK_UNASSOC, g, &u);
            u.owner = k->me;
            copy_str(u.owner_label, sizeof u.owner_label, k->e->callsign);
            if (k->x->fp == NULL) {
                nas_plan_fields pf;
                memset(&pf, 0, sizeof pf);
                pf.create = 1; /* a reminder track: a plan of its own */
                if (nas_plan_patch(k->e, k->a->label, &pf) != 0)
                    return "NOT CONNECTED";
            }
            if (etrk_put(k->e, k->a->label, k->me, &u) != 0)
                return "NOT CONNECTED";
            return what(k, "TRACK START");
        }
    }
    if (have_rec)
        etrk_del(k->e, k->a->label);
    if (ours(k))
        return take_from_coworker(k) != 0 ? "NOT CONNECTED" : what(k, "TRACK START");
    if (sent(nas_send_atc_data(k->e, V2_ATC_INIT_TRACK, k->a->session, NULL)))
        return "NOT CONNECTED";
    return what(k, "TRACK START");
}

/* QX [/OK] <FLID>: the track goes (/OK: someone else's). */
static const char *m_track_drop(msg_ctx *k)
{
    const char *err = need_own(k);
    nas_etrkrec r;
    if (etrk_get(k->e, k->a->label, &r)) {
        if (!nas_mine(k->e, r.owner, 0) && !k->cmd.ok)
            return "TRACK NOT OWNED";
        etrk_del(k->e, k->a->label);
        if (!owned(k->x))
            return what(k, "TRACK DROP");
    }
    if (err != NULL)
        return err;
    if (!owned(k->x))
        return "TRACK NOT OWNED";
    if (!ours(k)) { /* override: taken, then dropped */
        if (sent(nas_send_atc_data(k->e, V2_ATC_INIT_TRACK, k->a->session, NULL)))
            return "NOT CONNECTED";
    } else if (take_from_coworker(k) != 0) {
        return "NOT CONNECTED";
    }
    if (sent(nas_send_atc_data(k->e, V2_ATC_DROP_TRACK, k->a->session, NULL)))
        return "NOT CONNECTED";
    return what(k, "TRACK DROP");
}

/* QH F <location> <FLID>: the track stays at the location (FRZN), never
 * coasting, until a QT starts it again. */
static const char *m_freeze(msg_ctx *k)
{
    nas_etrkrec r;
    nas_geo g;
    int have = etrk_get(k->e, k->a->label, &r);
    const char *err = not_external(k);
    if (err != NULL)
        return err;
    if (!(have && nas_mine(k->e, r.owner, 0)) && !ours(k))
        return "TRACK NOT OWNED";
    if (k->cmd.nwhere == 0 || where_of(k->e, &k->cmd.where[0], &g, NULL) != 0)
        return "FORMAT";
    if (have) {
        r.mode = NAS_ETRK_FROZEN;
        r.lat = g.lat;
        r.lon = g.lon;
    } else {
        etrk_from(k->e, k->a, NAS_ETRK_FROZEN, g, &r);
        r.owner = k->x->trk.owner;
        copy_str(r.owner_label, sizeof r.owner_label, k->x->trk.owner_label);
    }
    if (etrk_put(k->e, k->a->label, r.owner, &r) != 0)
        return "NOT CONNECTED";
    push_one(k->e, k->a, K_TRK);
    push_one(k->e, k->a, K_BLK);
    return what(k, "TRACK FROZEN");
}

/* A flight plan readout: the flight, its route, its remarks. */
static const char *m_readout(msg_ctx *k)
{
    nas_ac *x = k->x;
    v2_msg m;
    nas_equip q;
    nas_owner_buf ob;
    char eq[65], dep[9], dest[9], alt[17], tas[9], code[8] = "----", route[600], rmk[400], tm[8], own[24] = "";
    long long t = nas_unix_s(k->e) % 86400;
    if (decode_plan(x, &m) != 0)
        return "NO FLIGHT PLAN";
    slice_str(eq, sizeof eq, m.u.fp.plan.aircraft);
    slice_str(dep, sizeof dep, m.u.fp.plan.dep);
    slice_str(dest, sizeof dest, m.u.fp.plan.dest);
    slice_str(alt, sizeof alt, m.u.fp.plan.alt);
    slice_str(tas, sizeof tas, m.u.fp.plan.tas);
    slice_str(route, sizeof route, m.u.fp.plan.route);
    slice_str(rmk, sizeof rmk, m.u.fp.plan.remarks);
    nas_equip_parse(eq, &q);
    if (x->have_track && x->trk.beacon <= 07777u)
        (void)nas_dec(code, sizeof code, nas_code_decimal(x->trk.beacon), 4);
    (void)nas_dec(tm, sizeof tm, (t / 3600) * 100 + (t % 3600) / 60, 4);
    if (owned(x)) {
        nas_owner_of_t(k->e, x->trk.owner, k->a->session, x->trk.owner_label, &ob);
        nas_cat(own, sizeof own, " (", ob.o.sector != NULL ? ob.o.sector : ob.o.callsign, ")", (const char *)NULL);
    }
    {
        char type[24];
        nas_alt pa;
        char ah[8] = "";
        nas_alt_parse(alt, &pa);
        if (pa.has_alt && !pa.has_low && !pa.vfr && !pa.otp)
            (void)nas_dec(ah, sizeof ah, pa.alt, 3);
        if (q.faa_suffix[0])
            nas_cat(type, sizeof type, q.type, "/", q.faa_suffix, (const char *)NULL);
        else
            copy_str(type, sizeof type, q.type);
        nas_cat(k->response, sizeof k->response, tm, " ", x->ecid, " ", x->name, own, " ", type, " ", code, " ", tas,
                " ", ah[0] ? ah : alt, "\n", dep, " ", route, " ", dest, rmk[0] ? "\n" : "", rmk, (const char *)NULL);
    }
    return what(k, "FLIGHT PLAN READOUT");
}

static const char *m_beacon(msg_ctx *k)
{
    const char *err = not_external(k);
    if (err != NULL)
        return err;
    if (k->cmd.has_beacon) {
        char code[5];
        (void)nas_dec(code, sizeof code, k->cmd.beacon, 4);
        if (sent(nas_send_atc_data(k->e, V2_ATC_BEACON, k->a->session, code)))
            return "NOT CONNECTED";
        return what(k, "BEACON CODE");
    }
    if (nas_code_request(k->e, NULL, k->a->session, slice_cstr(""), "ProcessEramMessage") != 0)
        return "NOT CONNECTED";
    return what(k, "BEACON CODE REQUEST");
}

/* QB <letter> <FLID>: the plan's equipment suffix. */
static const char *m_equip(msg_ctx *k)
{
    v2_msg m;
    nas_equip q;
    char eq[65], out[80], suffix[2];
    nas_plan_fields pf;
    const char *err = not_external(k);
    if (err != NULL)
        return err;
    if (decode_plan(k->x, &m) != 0)
        return "NO FLIGHT PLAN";
    slice_str(eq, sizeof eq, m.u.fp.plan.aircraft);
    nas_equip_parse(eq, &q);
    if (!q.type[0])
        return "AMENDMENT REJECTED";
    suffix[0] = k->cmd.equip;
    suffix[1] = '\0';
    nas_cat(out, sizeof out, q.type, "/", suffix, (const char *)NULL);
    memset(&pf, 0, sizeof pf);
    pf.aircraft = out;
    if (nas_plan_patch(k->e, k->a->label, &pf) != 0)
        return "AMENDMENT REJECTED";
    return what(k, "EQUIPMENT");
}

/* QB /V|/R|/T <FLID>: the voice type. */
static const char *m_voice(msg_ctx *k)
{
    char v[2];
    const char *err = not_external(k);
    if (err != NULL)
        return err;
    v[0] = (char)(k->cmd.voice + 32); /* lower case, as clients send it */
    v[1] = '\0';
    if (sent(nas_send_atc_data(k->e, V2_ATC_VOICE_TYPE, k->a->session, v)))
        return "NOT CONNECTED";
    return what(k, "VOICE TYPE");
}

static const char *m_on_freq(msg_ctx *k)
{
    nas_blockrec r;
    if (own_sector(k->e) == NULL)
        return "ILLEGAL SECTOR";
    blk_get(k->e, own_sector(k->e), k->a->label, &r);
    r.on_freq = !r.on_freq;
    if (blk_put(k->e, k->a, &r) != 0)
        return "NOT CONNECTED";
    push_one(k->e, k->a, K_TRK);
    return what(k, "ON FREQUENCY");
}

/* The departure message: the flight plan is active (an aircraft's, or a
 * plan whose aircraft is not here yet: by aircraft id or computer id). */
static const char *m_dm(msg_ctx *k)
{
    const nas_plan *p = NULL;
    v2c_aircraft *a;
    v2_msg m;
    char dep[9];
    size_t i;
    for (i = 0; i < k->e->pl.n && p == NULL; i++) {
        const nas_plan *q = &k->e->pl.p[i];
        if (q->shown[0] && (ieq(q->shown, k->cmd.flid) || ieq(q->label, k->cmd.flid) ||
                            (q->ecid[0] && strcmp(q->ecid, k->cmd.flid) == 0)))
            p = q;
    }
    if (p == NULL || v2_msg_decode(slice_make((const char *)p->msg, p->len), &m) != V2_MSG_OK)
        return k->cmd.flid_pick || find_flid(k->e, k->cmd.flid, 0) != NULL ? "NO FLIGHT PLAN" : "FLID NOT FOUND";
    slice_str(dep, sizeof dep, m.u.fp.plan.dep);
    a = nas_find_label(k->e, p->label);
    if (nas_plan_activate(k->e, p->label, a != NULL ? a->session : 0, dep) != 0)
        return "NOT CONNECTED";
    nas_cat(k->what, sizeof k->what, "DEPARTURE ", p->shown, (const char *)NULL);
    return NULL;
}

/* ---- routes ----------------------------------------------------------------------------------- */

/* The plan's route as elements. 0, or -1 (no plan). */
static int route_of(const nas_ac *x, nas_rt_text *t, char rmk[400])
{
    v2_msg m;
    char dep[9], dest[9], route[1024];
    if (decode_plan(x, &m) != 0)
        return -1;
    slice_str(dep, sizeof dep, m.u.fp.plan.dep);
    slice_str(dest, sizeof dest, m.u.fp.plan.dest);
    slice_str(route, sizeof route, m.u.fp.plan.route);
    if (rmk != NULL)
        slice_str(rmk, 400, m.u.fp.plan.remarks);
    nas_rt_split(dep, route, dest, t);
    return 0;
}

/* The route amended: the plan's route, departure and destination. */
static const char *route_amend(msg_ctx *k, const nas_rt_text *t)
{
    char route[1024], dep[16], dest[16];
    nas_plan_fields pf;
    nas_rt_join(t, route, sizeof route, dep, sizeof dep, dest, sizeof dest);
    memset(&pf, 0, sizeof pf);
    pf.route = route;
    pf.dep = dep;
    pf.dest = dest;
    if (nas_plan_patch(k->e, k->a->label, &pf) != 0)
        return "AMENDMENT REJECTED";
    return NULL;
}

static const char *const *ref_fixes(nas *e, size_t *n)
{
    static const char *refs[64];
    const nas_artcc *a = art(e);
    int f = a != NULL ? nas_artcc_facility(a, a->id) : -1;
    size_t i;
    *n = 0;
    for (i = 0; f >= 0 && i < a->fac[f].nref && *n < 64; i++)
        refs[(*n)++] = a->ids[a->fac[f].ref0 + i];
    return refs;
}

/* QU <locations> <FLID>: direct to the last of them (it is on the route
 * ahead), through the others, from the present position. */
static const char *m_direct(msg_ctx *k)
{
    nas_rt_text *t = malloc(sizeof *t), *out = malloc(sizeof *out);
    nas_rt_exp *x = malloc(sizeof *x);
    const char *fixes[NAS_ERAM_MAX_ELEMENTS];
    char names[NAS_ERAM_MAX_ELEMENTS][NAS_RT_ELEM], frd[24];
    const char *err = need_own(k);
    const char *const *refs;
    size_t i, nrefs;
    sample s;
    nas_geo pos;
    if (t == NULL || out == NULL || x == NULL) {
        err = "NOT CONNECTED";
        goto done;
    }
    if (err != NULL)
        goto done;
    if (route_of(k->x, t, NULL) != 0) {
        err = "NO FLIGHT PLAN";
        goto done;
    }
    if (take_sample(k->e, k->a, &s) != 0) {
        err = "FLID NOT FOUND";
        goto done;
    }
    pos.lat = s.lat;
    pos.lon = s.lon;
    for (i = 0; i < k->cmd.nwhere; i++) {
        const nas_eram_where *w = &k->cmd.where[i];
        if (w->kind == NAS_EW_TOKEN) {
            nas_geo g;
            if (nas_rt_location(&k->e->nav, w->text, &pos, year_now(k->e), &g) != 0) {
                err = "FORMAT";
                goto done;
            }
            copy_str(names[i], sizeof names[i], w->text);
        } else {
            nas_rt_latlon_text(w->lat, w->lon, names[i], sizeof names[i]);
        }
        fixes[i] = names[i];
    }
    nas_rt_expand(&k->e->nav, t, year_now(k->e), x);
    refs = ref_fixes(k->e, &nrefs);
    nas_rt_frd(&k->e->nav, refs, nrefs, pos, year_now(k->e), frd, sizeof frd);
    if (nas_rt_direct(t, x, pos, fixes, k->cmd.nwhere, frd, out) != 0) {
        err = "FIX NOT ON ROUTE";
        goto done;
    }
    if ((err = route_amend(k, out)) == NULL)
        (void)what(k, "ROUTE AMENDED");
done:
    free(t);
    free(out);
    free(x);
    return err;
}

/* The record of this sector's route line for a target ("" key: none). */
static int line_key(nas *e, const char *label, char key[NAS_FREC_KEY_MAX + 1])
{
    return own_sector(e) != NULL ? blk_key(own_sector(e), label, key) : -1;
}

static void local_line_set(nas *e, const char *aid, const nas_erouterec *r)
{
    size_t i, free_at = NAS_ERAM_LOCAL_LINES, oldest = 0;
    for (i = 0; i < NAS_ERAM_LOCAL_LINES; i++) {
        nas_erouterec *l = e->eram.local_line[i];
        if (l == NULL) {
            if (free_at == NAS_ERAM_LOCAL_LINES)
                free_at = i;
            continue;
        }
        if (strcmp(l->aid, aid) == 0) {
            if (r == NULL) {
                free(l);
                e->eram.local_line[i] = NULL;
            } else {
                *l = *r;
            }
            return;
        }
        if (e->eram.local_line[oldest] == NULL || (int32_t)(l->added_ms - e->eram.local_line[oldest]->added_ms) < 0)
            oldest = i;
    }
    if (r == NULL)
        return;
    if (free_at == NAS_ERAM_LOCAL_LINES) {
        free_at = oldest;
        free(e->eram.local_line[free_at]);
        e->eram.local_line[free_at] = NULL;
    }
    if ((e->eram.local_line[free_at] = malloc(sizeof *r)) != NULL)
        *e->eram.local_line[free_at] = *r;
}

/* QU [<minutes>|/M] <FLID>: the route from the present position, for that
 * long (default 20 minutes; /M all of it); the sector's displays show it. */
static const char *m_route_show(msg_ctx *k)
{
    nas_rt_text *t = malloc(sizeof *t);
    nas_rt_exp *x = malloc(sizeof *x);
    nas_erouterec *r = malloc(sizeof *r);
    nas_geo pts[NAS_EROUTE_PTS];
    const char *err = NULL;
    sample s;
    nas_geo pos;
    size_t n, i;
    int term = 0;
    if (t == NULL || x == NULL || r == NULL) {
        err = "NOT CONNECTED";
        goto done;
    }
    if (route_of(k->x, t, NULL) != 0) {
        err = "NO FLIGHT PLAN";
        goto done;
    }
    if (take_sample(k->e, k->a, &s) != 0) {
        err = "FLID NOT FOUND";
        goto done;
    }
    pos.lat = s.lat;
    pos.lon = s.lon;
    nas_rt_expand(&k->e->nav, t, year_now(k->e), x);
    n = nas_rt_line(t, x, pos, s.has_gs ? (double)s.gs : 0.0, k->cmd.minutes < 0 ? NAS_ERAM_ROUTE_MIN : k->cmd.minutes,
                    pts, NAS_EROUTE_PTS, &term);
    memset(r, 0, sizeof *r);
    copy_str(r->aid, sizeof r->aid, k->x->name);
    r->added_ms = nas_net_ms(k->e);
    r->to_term = (uint8_t)term;
    for (i = 0; i < n; i++) {
        r->pt[i][0] = pts[i].lat;
        r->pt[i][1] = pts[i].lon;
    }
    r->n = (uint16_t)n;
    if (may_share(k->e)) {
        char key[NAS_FREC_KEY_MAX + 1];
        buf b;
        int rc;
        if (line_key(k->e, k->a->label, key) != 0) {
            err = "ILLEGAL SECTOR";
            goto done;
        }
        buf_init(&b, 4096);
        nas_put_erouterec(&b, r);
        rc = nas_rec_put(k->e, art(k->e)->id, NAS_FK_ERAM_ROUTE, key, k->a->session, &b);
        buf_free(&b);
        if (rc != 0) {
            err = "NOT CONNECTED";
            goto done;
        }
    } else {
        local_line_set(k->e, k->x->name, r);
        sync_list_kind(k->e, L_LINES);
    }
    (void)what(k, "ROUTE DISPLAY");
done:
    free(t);
    free(x);
    free(r);
    return err;
}

static int e_line_match(const msg_ctx *k, size_t i)
{
    const nas_erouterec *l = k->e->eram.local_line[i];
    return l != NULL && (k->a == NULL || strcmp(l->aid, k->x->name) == 0);
}

/* QU <FLID>: its line goes; QU: every line of the sector. */
static const char *m_route_clear(msg_ctx *k)
{
    if (!may_share(k->e)) {
        size_t i;
        for (i = 0; i < NAS_ERAM_LOCAL_LINES; i++)
            if (e_line_match(k, i)) {
                free(k->e->eram.local_line[i]);
                k->e->eram.local_line[i] = NULL;
            }
        sync_list_kind(k->e, L_LINES);
    } else if (k->a != NULL) {
        char key[NAS_FREC_KEY_MAX + 1];
        if (line_key(k->e, k->a->label, key) == 0 && nas_frec_get(k->e, art(k->e)->id, NAS_FK_ERAM_ROUTE, key))
            nas_frec_del(k->e, art(k->e)->id, NAS_FK_ERAM_ROUTE, key);
    } else {
        const char *sec = list_sector(k->e);
        size_t i = nas_frec_count(k->e);
        while (i-- > 0) {
            const nas_frec *f = nas_frec_at(k->e, i);
            if (under_sector(k->e, f, NAS_FK_ERAM_ROUTE, sec) != NULL) {
                char key[NAS_FREC_KEY_MAX + 1];
                copy_str(key, sizeof key, f->key);
                nas_frec_del(k->e, art(k->e)->id, NAS_FK_ERAM_ROUTE, key);
                i = nas_frec_count(k->e); /* the list changed */
            }
        }
    }
    if (k->a == NULL) {
        copy_str(k->what, sizeof k->what, "ROUTE DISPLAY DELETED");
        return NULL;
    }
    return what(k, "ROUTE DISPLAY DELETED");
}

/* ---- quick look, CRR groups --------------------------------------------------------------------- */

/* QL [<sector>...]: each sector's tracks shown full (again: not); QL
 * alone: none. Shared by the sector's displays. */
static const char *m_quicklook(msg_ctx *k)
{
    nas_eqlrec q;
    size_t i;
    ql_view(k->e, &q);
    if (k->cmd.nsectors == 0) {
        q.n = 0;
    } else {
        for (i = 0; i < k->cmd.nsectors; i++)
            if (!sector_known(k->e, k->cmd.sectors[i]))
                return "ILLEGAL SECTOR";
        for (i = 0; i < k->cmd.nsectors; i++) {
            uint8_t j;
            int had = 0;
            for (j = 0; j < q.n; j++)
                if (ieq(q.sector[j], k->cmd.sectors[i])) {
                    memmove(&q.sector[j], &q.sector[j + 1], sizeof q.sector[0] * (size_t)(q.n - j - 1u));
                    q.n--;
                    had = 1;
                    break;
                }
            if (!had && q.n < NAS_EQL_MAX)
                copy_str(q.sector[q.n++], sizeof q.sector[0], k->cmd.sectors[i]);
        }
    }
    if (may_share(k->e)) {
        buf b;
        int rc;
        buf_init(&b, 256);
        nas_put_eqlrec(&b, &q);
        rc = nas_rec_put(k->e, art(k->e)->id, NAS_FK_ERAM_QL, own_sector(k->e), 0, &b);
        buf_free(&b);
        if (rc != 0)
            return "NOT CONNECTED";
        k->e->eram.have_ql = 0;
    } else {
        k->e->eram.have_ql = 1;
        k->e->eram.ql = q;
        v2c_each(k->e->c, resend_block, k->e);
    }
    copy_str(k->what, sizeof k->what, q.n ? "QUICK LOOK" : "QUICK LOOK OFF");
    return NULL;
}

static int crr_get(nas *e, const char *label, nas_ecrrrec *g, char key[NAS_FREC_KEY_MAX + 1])
{
    const nas_frec *f;
    if (own_sector(e) == NULL || blk_key(own_sector(e), label, key) != 0)
        return 0;
    f = nas_frec_get(e, art(e)->id, NAS_FK_ERAM_CRR, key);
    return f != NULL && nas_read_ecrrrec(slice_make((const char *)f->val, f->len), g) == 0;
}

static int crr_put(nas *e, const char *key, const nas_ecrrrec *g)
{
    buf b;
    int rc;
    buf_init(&b, 512);
    nas_put_ecrrrec(&b, g);
    rc = nas_rec_put(e, art(e)->id, NAS_FK_ERAM_CRR, key, 0, &b);
    buf_free(&b);
    return rc;
}

/* An aircraft leaves every group of the sector but keep. */
static int crr_leave_others(nas *e, const char *name, const char *keep)
{
    const char *sec = list_sector(e);
    size_t i;
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *f = nas_frec_at(e, i);
        const char *label = under_sector(e, f, NAS_FK_ERAM_CRR, sec);
        nas_ecrrrec g;
        uint8_t j;
        char key[NAS_FREC_KEY_MAX + 1];
        if (label == NULL || strcmp(label, keep) == 0 ||
            nas_read_ecrrrec(slice_make((const char *)f->val, f->len), &g) != 0)
            continue;
        for (j = 0; j < g.n; j++)
            if (strcmp(g.member[j], name) == 0) {
                memmove(&g.member[j], &g.member[j + 1], sizeof g.member[0] * (size_t)(g.n - j - 1u));
                g.n--;
                copy_str(key, sizeof key, f->key);
                if (crr_put(e, key, &g) != 0)
                    return -1;
                break;
            }
    }
    return 0;
}

/* The aircraft of an LF message: every one in view with a full block. */
static const char *crr_members(msg_ctx *k, v2c_aircraft **out)
{
    size_t i;
    for (i = 0; i < k->cmd.nacs; i++) {
        v2c_aircraft *a = find_flid(k->e, k->cmd.acs[i], k->cmd.ac_pick[i]);
        if (a == NULL)
            return "FLID NOT FOUND";
        if (block_format(k->e, a) != NAS_EDB_FDB)
            return "NO FDB";
        out[i] = a;
    }
    return NULL;
}

/* Toggle (add: 1 add only) the members of a group. */
static const char *crr_apply(msg_ctx *k, const char *key, const char *label, nas_ecrrrec *g, int add_only)
{
    v2c_aircraft *acs[NAS_ERAM_CRR_ACS];
    const char *err = crr_members(k, acs);
    size_t i;
    if (err != NULL)
        return err;
    for (i = 0; i < k->cmd.nacs; i++) {
        const char *name = acx(acs[i])->name;
        uint8_t j;
        int had = 0;
        for (j = 0; j < g->n; j++)
            if (strcmp(g->member[j], name) == 0) {
                had = 1;
                if (!add_only) {
                    memmove(&g->member[j], &g->member[j + 1], sizeof g->member[0] * (size_t)(g->n - j - 1u));
                    g->n--;
                }
                break;
            }
        if (!had) {
            if (g->n == NAS_ECRR_MEMBERS)
                return "GROUP FULL";
            if (crr_leave_others(k->e, name, label) != 0)
                return "NOT CONNECTED";
            copy_str(g->member[g->n++], sizeof g->member[0], name);
        }
    }
    return crr_put(k->e, key, g) != 0 ? "NOT CONNECTED" : NULL;
}

/* LF <location> [<label>] [<aircraft>...]: a group (its label the fix's
 * when none is given), its colour the sector's selected one. */
static const char *m_crr(msg_ctx *k)
{
    nas_ecrrrec g;
    nas_sectorrec sc;
    nas_geo p;
    char key[NAS_FREC_KEY_MAX + 1], label[8];
    const char *err;
    if (!may_share(k->e))
        return own_sector(k->e) == NULL ? "ILLEGAL SECTOR" : "REJECT - NOT ACTIVE";
    if (where_of(k->e, &k->cmd.where[0], &p, NULL) != 0)
        return "FORMAT";
    if (k->cmd.label[0]) {
        copy_str(label, sizeof label, k->cmd.label);
    } else {
        /* a fix's name (no radial and distance) is the label */
        const nas_eram_where *w = &k->cmd.where[0];
        size_t i, n = strlen(w->text);
        int name = w->kind == NAS_EW_TOKEN && n >= 1 && n <= 5;
        for (i = 0; name && i < n; i++)
            name = (w->text[i] >= 'A' && w->text[i] <= 'Z') || (w->text[i] >= '0' && w->text[i] <= '9');
        if (!name || nas_navdata_fix(&k->e->nav, w->text, NULL) == NULL)
            return "NOT ENOUGH PARAMETERS";
        copy_str(label, sizeof label, w->text);
    }
    if (!crr_get(k->e, label, &g, key)) {
        memset(&g, 0, sizeof g);
        if (blk_key(own_sector(k->e), label, key) != 0)
            return "FORMAT";
    }
    sector_config(k->e, own_sector(k->e), &sc);
    g.color = (uint8_t)sc.crr_color;
    g.lat = p.lat;
    g.lon = p.lon;
    if ((err = crr_apply(k, key, label, &g, 1)) != NULL)
        return err;
    nas_cat(k->what, sizeof k->what, "CRR ", label, (const char *)NULL);
    return NULL;
}

/* LF <label> <aircraft>...: each joins the group, or leaves it. */
static const char *m_crr_toggle(msg_ctx *k)
{
    nas_ecrrrec g;
    char key[NAS_FREC_KEY_MAX + 1];
    const char *err;
    if (!may_share(k->e))
        return own_sector(k->e) == NULL ? "ILLEGAL SECTOR" : "REJECT - NOT ACTIVE";
    if (!crr_get(k->e, k->cmd.label, &g, key))
        return "ILLEGAL LABEL";
    if ((err = crr_apply(k, key, k->cmd.label, &g, 0)) != NULL)
        return err;
    nas_cat(k->what, sizeof k->what, "CRR ", k->cmd.label, (const char *)NULL);
    return NULL;
}

/* ---- range readouts ------------------------------------------------------------------------------- */

static double mag_bearing(nas *e, double from_lat, double from_lon, double to_lat, double to_lon)
{
    double t = nas_rt_bearing(from_lat, from_lon, to_lat, to_lon);
    return nas_true_to_mag(t, from_lat, from_lon, year_now(e));
}

/* LA <location|track> <location> [/<speed>|T/<speed>|T]. */
static const char *m_range(msg_ctx *k)
{
    nas_geo a, b;
    v2c_aircraft *trk = NULL;
    double nm, brg;
    int gs = 0;
    if (where_of(k->e, &k->cmd.where[0], &a, &trk) != 0 || where_of(k->e, &k->cmd.where[1], &b, NULL) != 0)
        return "FORMAT";
    nm = nas_rt_dist(a.lat, a.lon, b.lat, b.lon);
    brg = k->cmd.bearing_true ? nas_rt_bearing(a.lat, a.lon, b.lat, b.lon) : mag_bearing(k->e, a.lat, a.lon, b.lat, b.lon);
    if (k->cmd.has_speed) {
        gs = k->cmd.speed_kt;
    } else if (trk != NULL && !k->cmd.bearing_true) {
        sample s;
        if (take_sample(k->e, trk, &s) == 0 && s.has_gs)
            gs = s.gs;
    }
    nas_eram_range_text(brg, k->cmd.bearing_true, nm, gs, k->what, sizeof k->what);
    return NULL;
}

/* LB <fix>[/<speed>] <location|track>: from there to the fix. */
static const char *m_range_fix(msg_ctx *k)
{
    nas_geo f, p;
    v2c_aircraft *trk = NULL;
    int gs = 0;
    if (nas_rt_location(&k->e->nav, k->cmd.fix, NULL, year_now(k->e), &f) != 0)
        return "ILLEGAL FIX";
    if (where_of(k->e, &k->cmd.where[0], &p, &trk) != 0)
        return "FORMAT";
    if (k->cmd.has_speed) {
        gs = k->cmd.speed_kt;
    } else if (trk != NULL) {
        sample s;
        if (take_sample(k->e, trk, &s) == 0 && s.has_gs)
            gs = s.gs;
    }
    nas_eram_range_text(mag_bearing(k->e, p.lat, p.lon, f.lat, f.lon), 0, nas_rt_dist(p.lat, p.lon, f.lat, f.lon), gs,
                        k->what, sizeof k->what);
    return NULL;
}

/* LC <fix>/<time> <track>: the speed that puts it over the fix then. */
static const char *m_speed_adj(msg_ctx *k)
{
    nas_geo f, p;
    v2c_aircraft *trk = NULL;
    sample s;
    long long now = nas_unix_s(k->e) % 86400, at = (k->cmd.hhmm / 100) * 3600 + (k->cmd.hhmm % 100) * 60;
    if (nas_rt_location(&k->e->nav, k->cmd.fix, NULL, year_now(k->e), &f) != 0)
        return "ILLEGAL FIX";
    if (where_of(k->e, &k->cmd.where[0], &p, &trk) != 0 || trk == NULL || take_sample(k->e, trk, &s) != 0)
        return "FLID NOT FOUND";
    if (at <= now)
        at += 86400;
    nas_eram_speed_text(nas_rt_dist(p.lat, p.lon, f.lat, f.lon), (double)(at - now), s.has_gs ? s.gs : 0, k->what,
                        sizeof k->what);
    return NULL;
}

/* ---- amendments ------------------------------------------------------------------------------------ */

/* Remarks as amended: the voice mark the old ones had stays. */
static void remarks_with_voice(const char *old, const char *text, char *out, size_t cap)
{
    const char *marks[3] = {"/V/", "/R/", "/T/"};
    size_t i;
    copy_str(out, cap, text);
    for (i = 0; i < 3; i++)
        if (strstr(old, marks[i]) != NULL && strstr(text, marks[i]) == NULL) {
            char tmp[400];
            nas_cat(tmp, sizeof tmp, text, text[0] ? " " : "", marks[i], (const char *)NULL);
            copy_str(out, cap, tmp);
        }
}

/* AM <FLID> [<field> <value>]...: a readout, or the fields amended. */
static const char *m_amend(msg_ctx *k)
{
    nas_rt_text *t = NULL, *out = NULL;
    nas_plan_fields pf;
    char rmk_old[400] = "", rmk[400], route[1024], dep[16], dest[16], alt[16];
    const char *err = not_external(k);
    size_t i;
    if (err != NULL)
        return err;
    if (k->cmd.nam == 0)
        return m_readout(k);
    if (k->x->fp == NULL)
        return "NO FLIGHT PLAN";
    memset(&pf, 0, sizeof pf);
    for (i = 0; i < k->cmd.nam; i++) {
        const char *v = k->cmd.am[i].value;
        switch (k->cmd.am[i].field) {
        case NAS_AM_TYP: pf.aircraft = v; break;
        case NAS_AM_SPD: pf.tas = v; break;
        case NAS_AM_ALT: {
            nas_eram_cmd c;
            memset(&c, 0, sizeof c);
            if (v[0] >= '0' && v[0] <= '9' && strchr(v, 'B') == NULL) {
                c.alt = atoi_digits(v);
                c.has_alt = 1;
            } else {
                copy_str(alt, sizeof alt, v);
                pf.alt = alt;
                break;
            }
            plan_alt_text(&c, alt, sizeof alt);
            pf.alt = alt;
            break;
        }
        case NAS_AM_RMK: {
            if (t == NULL && (t = malloc(sizeof *t)) == NULL)
                goto oom;
            (void)route_of(k->x, t, rmk_old);
            remarks_with_voice(rmk_old, v, rmk, sizeof rmk);
            pf.remarks = rmk;
            break;
        }
        case NAS_AM_RTE:
            if ((t == NULL && (t = malloc(sizeof *t)) == NULL) || (out == NULL && (out = malloc(sizeof *out)) == NULL))
                goto oom;
            if (route_of(k->x, t, NULL) != 0 || nas_rt_splice(t, v, out) != 0) {
                free(t);
                free(out);
                return "FORMAT";
            }
            nas_rt_join(out, route, sizeof route, dep, sizeof dep, dest, sizeof dest);
            pf.route = route;
            pf.dep = dep;
            pf.dest = dest;
            break;
        default: break; /* BCN below */
        }
    }
    err = NULL;
    if ((pf.aircraft || pf.tas || pf.alt || pf.remarks || pf.route) && nas_plan_patch(k->e, k->a->label, &pf) != 0)
        err = "AMENDMENT REJECTED";
    for (i = 0; err == NULL && i < k->cmd.nam; i++) {
        if (k->cmd.am[i].field == NAS_AM_BCN && k->cmd.has_beacon) {
            char code[5];
            (void)nas_dec(code, sizeof code, k->cmd.beacon, 4);
            if (sent(nas_send_atc_data(k->e, V2_ATC_BEACON, k->a->session, code)))
                err = "NOT CONNECTED";
        }
        if (k->cmd.am[i].field == NAS_AM_ALT && pf.alt != NULL) {
            nas_alt pa;
            char ft[12];
            nas_alt_parse(pf.alt, &pa);
            if (pa.has_alt) {
                feet(ft, sizeof ft, pa.alt);
                if (sent(nas_send_atc_data(k->e, V2_ATC_FINAL_ALT, k->a->session, ft)))
                    err = "NOT CONNECTED";
            }
        }
    }
    free(t);
    free(out);
    return err != NULL ? err : what(k, "AMENDED");
oom:
    free(t);
    free(out);
    return "NOT CONNECTED";
}

/* VP <type> <route> <FLID>: a VFR plan for a track that has no active one. */
static const char *m_vfr_plan(msg_ctx *k)
{
    nas_plan_fields pf;
    nas_rt_text *t;
    char route[1024], dep[16], dest[16];
    v2_msg m;
    char pdep[9] = "";
    if (!owned(k->x) && !has_etrk(k->e, k->a))
        return "TRACK NOT OWNED";
    if (decode_plan(k->x, &m) == 0) {
        slice_str(pdep, sizeof pdep, m.u.fp.plan.dep);
        if (nas_plan_activated(k->e, k->a, k->a->label, pdep))
            return "FP ACTIVE";
    }
    if ((t = malloc(sizeof *t)) == NULL)
        return "NOT CONNECTED";
    /* airports at either end are the departure and destination */
    nas_rt_split("", k->cmd.route, "", t);
    if (t->n > 0 && nas_navdata_airport(&k->e->nav, t->el[0]) != NULL)
        t->has_dep = 1;
    if (t->n > 1 && nas_navdata_airport(&k->e->nav, t->el[t->n - 1u]) != NULL)
        t->has_dest = 1;
    nas_rt_join(t, route, sizeof route, dep, sizeof dep, dest, sizeof dest);
    free(t);
    memset(&pf, 0, sizeof pf);
    pf.create = 1;
    pf.rules = "V";
    pf.aircraft = k->cmd.type;
    pf.route = route;
    pf.dep = dep;
    pf.dest = dest;
    pf.alt = "VFR";
    if (nas_plan_patch(k->e, k->a->label, &pf) != 0)
        return "AMENDMENT REJECTED";
    return what(k, "VFR FLIGHT PLAN");
}

/* RF <FLID> <facility>: a flight plan transfer, accepted. */
static const char *m_transfer(msg_ctx *k)
{
    const nas_artcc *a = art(k->e);
    size_t i;
    int known = 0;
    for (i = 0; i < k->e->nartcc && !known; i++)
        known = ieq(k->e->artcc[i].id, k->cmd.facility) || nas_artcc_facility(&k->e->artcc[i], k->cmd.facility) >= 0;
    if (!known && a != NULL) {
        int f = nas_artcc_facility(a, a->id);
        for (i = 0; f >= 0 && i < a->fac[f].nnbr && !known; i++)
            known = ieq(a->ids[a->fac[f].nbr0 + i], k->cmd.facility);
    }
    if (!known)
        return "ILLEGAL FACILITY";
    if (k->x->fp == NULL)
        return "NO FLIGHT PLAN";
    nas_cat(k->what, sizeof k->what, "FP TRANSFER ", k->x->name, " ", k->cmd.facility, (const char *)NULL);
    return NULL;
}

/* ---- tracks apart from their targets, by messages ---------------------------------------------- */

/* A message for a record track whose aircraft is not in view: drops,
 * starts, handoffs. NULL: the message is not for one. */
static const char *m_record(msg_ctx *k, int *handled)
{
    nas_etrkrec r;
    const char *key = etrk_by_flid(k->e, k->cmd.flid, &r);
    char label[NAS_FREC_KEY_MAX + 1];
    uint64_t to;
    const char *err;
    *handled = key != NULL;
    if (key == NULL)
        return NULL;
    copy_str(label, sizeof label, key);
    nas_cat(k->what, sizeof k->what, "", (const char *)NULL);
    if ((err = gate(k)) != NULL && k->cmd.kind != NAS_EM_PICK)
        return err;
    if (external_session(k->e, r.owner))
        return "EXTERNAL TRACK";
    switch (k->cmd.kind) {
    case NAS_EM_TRACK_DROP:
        if (!nas_mine(k->e, r.owner, 0) && !k->cmd.ok)
            return "TRACK NOT OWNED";
        etrk_del(k->e, label);
        nas_cat(k->what, sizeof k->what, "TRACK DROP ", r.aid, (const char *)NULL);
        return NULL;
    case NAS_EM_TRACK_START:
        if (!nas_mine(k->e, r.owner, 0))
            return "TRACK OWNED";
        if (r.mode == NAS_ETRK_FROZEN) {
            r.mode = NAS_ETRK_UNASSOC;
            if (etrk_put(k->e, label, r.owner, &r) != 0)
                return "NOT CONNECTED";
        }
        nas_cat(k->what, sizeof k->what, "TRACK START ", r.aid, (const char *)NULL);
        return NULL;
    case NAS_EM_HANDOFF:
        if ((err = to_sector(k, 0, &to)) != NULL)
            return err;
        if (!nas_mine(k->e, r.owner, 0))
            return "TRACK NOT OWNED";
        r.ho_to = to;
        if (etrk_put(k->e, label, r.owner, &r) != 0)
            return "NOT CONNECTED";
        nas_cat(k->what, sizeof k->what, "HANDOFF ", r.aid, (const char *)NULL);
        return NULL;
    case NAS_EM_PICK:
        if (r.ho_to != 0 && nas_mine(k->e, r.ho_to, 0)) {
            if (gate(k) != NULL)
                return gate(k);
            r.owner = k->me;
            copy_str(r.owner_label, sizeof r.owner_label, k->e->callsign);
            r.ho_to = 0;
            if (etrk_put(k->e, label, k->me, &r) != 0)
                return "NOT CONNECTED";
            nas_cat(k->what, sizeof k->what, "HANDOFF ACCEPTED ", r.aid, (const char *)NULL);
            return NULL;
        }
        if (r.ho_to != 0 && nas_mine(k->e, r.owner, 0)) {
            if (gate(k) != NULL)
                return gate(k);
            r.ho_to = 0;
            if (etrk_put(k->e, label, r.owner, &r) != 0)
                return "NOT CONNECTED";
            nas_cat(k->what, sizeof k->what, "HANDOFF RECALLED ", r.aid, (const char *)NULL);
            return NULL;
        }
        nas_cat(k->what, sizeof k->what, "NO CHANGE ", r.aid, (const char *)NULL);
        return NULL;
    default: *handled = 0; return NULL;
    }
}

/* ---- dispatch ------------------------------------------------------------------------------------- */

static const char *run_one(msg_ctx *k);

/* Several flights separated by '/' (QQ, QU): every one must be there; the
 * first refusal stops the rest. */
#define MULTI_FLIDS 8
static const char *run_multi(msg_ctx *k)
{
    char all[sizeof k->cmd.flid], ids[MULTI_FLIDS][sizeof k->cmd.flid], whats[MULTI_FLIDS][64];
    const char *p = all, *err = NULL;
    size_t n = 0, i;
    copy_str(all, sizeof all, k->cmd.flid);
    while (*p != '\0') {
        const char *q = strchr(p, '/');
        size_t len = q != NULL ? (size_t)(q - p) : strlen(p);
        if (len == 0 || n == MULTI_FLIDS)
            return "FORMAT";
        memcpy(ids[n], p, len);
        ids[n++][len] = '\0';
        p += len + (q != NULL);
        if (q != NULL && *p == '\0')
            return "FORMAT";
    }
    for (i = 0; i < n; i++)
        if (find_flid(k->e, ids[i], 0) == NULL)
            return "FLID NOT FOUND";
    for (i = 0; i < n && err == NULL; i++) {
        copy_str(k->cmd.flid, sizeof k->cmd.flid, ids[i]);
        k->what[0] = '\0';
        err = run_one(k);
        copy_str(whats[i], sizeof whats[i], k->what);
    }
    if (err == NULL && n > 1) {
        /* the first line names them all */
        const char *sp = strrchr(whats[0], ' ');
        char tmp[64];
        size_t lead = sp ? (size_t)(sp - whats[0]) : 0;
        copy_str(tmp, sizeof tmp, whats[0]);
        tmp[lead] = '\0';
        nas_cat(k->what, sizeof k->what, tmp, " ", all, (const char *)NULL);
    }
    return err;
}

static const char *run(msg_ctx *k, const nas_eram_msg *msg)
{
    nas_eram_parse(msg, &k->cmd);
    switch (k->cmd.kind) {
    case NAS_EM_BAD: return k->cmd.err;
    case NAS_EM_DM: return gate(k) != NULL ? gate(k) : m_dm(k);
    case NAS_EM_QUICKLOOK: return m_quicklook(k);
    case NAS_EM_RANGE: return m_range(k);
    case NAS_EM_RANGE_FIX: return m_range_fix(k);
    case NAS_EM_SPEED_ADJ: return m_speed_adj(k);
    case NAS_EM_CRR: return gate(k) != NULL ? gate(k) : m_crr(k);
    case NAS_EM_CRR_TOGGLE: return gate(k) != NULL ? gate(k) : m_crr_toggle(k);
    case NAS_EM_ROUTE_CLEAR:
        if (k->cmd.flid[0] == '\0')
            return m_route_clear(k);
        break;
    default: break;
    }
    if ((k->cmd.kind == NAS_EM_INTERIM || k->cmd.kind == NAS_EM_ROUTE_SHOW || k->cmd.kind == NAS_EM_ROUTE_CLEAR) &&
        !k->cmd.flid_pick && strchr(k->cmd.flid, '/') != NULL)
        return run_multi(k);
    return run_one(k);
}

static const char *run_one(msg_ctx *k)
{
    k->a = find_flid(k->e, k->cmd.flid, k->cmd.flid_pick);
    if (k->a != NULL && has_etrk(k->e, k->a) &&
        (k->cmd.kind == NAS_EM_HANDOFF || (k->cmd.kind == NAS_EM_PICK && !owned(acx(k->a))))) {
        int handled;
        const char *err = m_record(k, &handled);
        if (handled)
            return err;
    }
    if (k->a == NULL) {
        int handled;
        const char *err = m_record(k, &handled);
        if (handled)
            return err;
        return "FLID NOT FOUND";
    }
    k->x = acx(k->a);
    init_ac(k->x);
    switch (k->cmd.kind) {
    case NAS_EM_PICK:
    case NAS_EM_READOUT:
    case NAS_EM_LEADER:
    case NAS_EM_HSF_TOGGLE:
    case NAS_EM_ROUTE_SHOW:
    case NAS_EM_ROUTE_CLEAR: break; /* the display's own: allowed to anyone */
    case NAS_EM_AMEND:
        if (k->cmd.nam == 0)
            break; /* a readout */
        /* fall through */
    default:
        if (gate(k) != NULL)
            return gate(k);
    }
    switch (k->cmd.kind) {
    case NAS_EM_PICK: return m_pick(k);
    case NAS_EM_HANDOFF: return m_handoff(k);
    case NAS_EM_ASSIGNED: return m_assigned(k);
    case NAS_EM_INTERIM: return m_interim(k);
    case NAS_EM_REPORTED: return m_reported(k);
    case NAS_EM_LEADER: return m_leader(k);
    case NAS_EM_HSF: return m_hsf(k);
    case NAS_EM_HSF_TOGGLE: return m_hsf_toggle(k);
    case NAS_EM_POINTOUT: return m_pointout(k);
    case NAS_EM_PO_ACK: return m_po_ack(k);
    case NAS_EM_PO_LDB: return m_po_ldb(k);
    case NAS_EM_HALO: return m_halo(k);
    case NAS_EM_TRACK_START: return m_track_start(k);
    case NAS_EM_TRACK_DROP: return m_track_drop(k);
    case NAS_EM_FREEZE: return m_freeze(k);
    case NAS_EM_READOUT: return m_readout(k);
    case NAS_EM_BEACON: return m_beacon(k);
    case NAS_EM_EQUIP: return m_equip(k);
    case NAS_EM_VOICE: return m_voice(k);
    case NAS_EM_ON_FREQ: return m_on_freq(k);
    case NAS_EM_ROUTE_SHOW: return m_route_show(k);
    case NAS_EM_ROUTE_CLEAR: return m_route_clear(k);
    case NAS_EM_DIRECT: return m_direct(k);
    case NAS_EM_AMEND: return m_amend(k);
    case NAS_EM_VFR_PLAN: return m_vfr_plan(k);
    case NAS_EM_TRANSFER: return m_transfer(k);
    default: return "FORMAT";
    }
}

void nas_eram_message(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r)
{
    nas_eram_msg msg;
    msg_ctx *k;
    const char *err;
    const char *lines[2];
    buf *b;
    if (nas_read_eram_msg(r, &msg) != 0) {
        nas_fail(c, inv, method, "Malformed message.");
        return;
    }
    k = calloc(1, sizeof *k);
    if (k == NULL) {
        nas_fail(c, inv, method, "Out of memory.");
        return;
    }
    k->e = e;
    k->me = me(e);
    if (e->owner != c || e->state != NAS_S_ONLINE)
        err = "NOT CONNECTED";
    else
        err = run(k, &msg);
    if (err != NULL) {
        log_debug("nas: ERAM message %s: %s", k->cmd.code[0] ? k->cmd.code : "(implied)", err);
        lines[0] = err;
    } else {
        lines[0] = "ACCEPT";
        lines[1] = k->what;
    }
    b = nas_hub_begin_result(c->h, inv);
    nas_put_eram_result(b, err == NULL, lines, err == NULL && k->what[0] ? 2u : 1u,
                        k->response[0] ? k->response : NULL);
    nas_hub_send(c->h);
    free(k);
}

static v2c_aircraft *pilot_named(nas *e, const char *cs)
{
    v2c_aircraft *a = cs && cs[0] ? nas_find_name(e, cs) : NULL;
    return is_pilot(a) ? a : NULL;
}

void nas_eram_dwell(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r)
{
    char aid[32];
    v2c_aircraft *a;
    if (mp_read_cstr(r, aid, sizeof aid) != 0) {
        nas_fail(c, inv, method, "Malformed request.");
        return;
    }
    if (e->owner != c || e->state != NAS_S_ONLINE) {
        nas_fail(c, inv, method, "Start a session first.");
        return;
    }
    a = pilot_named(e, aid);
    if (a == NULL) {
        nas_fail(c, inv, method, "No such aircraft.");
        return;
    }
    {
        nas_blockrec br;
        init_ac(acx(a));
        blk_begin(e, a, &br);
        br.dwell = !br.dwell;
        if (blk_end(e, a, &br) != 0) {
            nas_fail(c, inv, method, "The data block could not be changed.");
            return;
        }
    }
    push_one(e, a, K_BLK);
    nas_hub_complete_void(c->h, inv);
}

void nas_eram_clear_pointout(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r)
{
    char aid[32], id[NAS_ERAM_TOKEN_MAX];
    v2c_aircraft *a;
    const v2_track_po *po;
    if (mp_read_cstr(r, aid, sizeof aid) != 0 || mp_read_cstr(r, id, sizeof id) != 0) {
        nas_fail(c, inv, method, "Malformed request.");
        return;
    }
    if (e->owner != c || e->state != NAS_S_ONLINE) {
        nas_fail(c, inv, method, "Start a session first.");
        return;
    }
    if (!may_share(e)) {
        nas_fail(c, inv, method, own_sector(e) == NULL ? "No ERAM sector." : "Activate the session first.");
        return;
    }
    a = pilot_named(e, aid);
    po = a != NULL ? po_by_id(acx(a), id) : NULL;
    if (po == NULL) {
        nas_fail(c, inv, method, "No such point-out.");
        return;
    }
    if (nas_mine(e, po->from, 0)) {
        /* ours: the point-out ends for everyone */
        if (nas_send_atc_data_to(e, V2_ATC_POINTOUT_RECALL, po->to, a->session, NULL) != 0) {
            nas_fail(c, inv, method, "Not connected.");
            return;
        }
    } else {
        /* off this sector's displays */
        nas_blockrec br;
        blk_get(e, own_sector(e), a->label, &br);
        if (!po_cleared(&br, po)) {
            if (br.ncleared == NAS_BLOCK_CLEARED) {
                memmove(&br.cleared[0], &br.cleared[1], sizeof br.cleared[0] * (NAS_BLOCK_CLEARED - 1u));
                br.ncleared--;
            }
            br.cleared[br.ncleared][0] = po->from;
            br.cleared[br.ncleared][1] = po->to;
            br.ncleared++;
            if (blk_put(e, a, &br) != 0) {
                nas_fail(c, inv, method, "The point-out could not be cleared.");
                return;
            }
        }
        push_one(e, a, K_TRK);
        push_one(e, a, K_BLK);
    }
    nas_hub_complete_void(c->h, inv);
}

void nas_eram_set_config(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r)
{
    int vv, crr;
    size_t i;
    if (nas_read_eram_sector_config(r, &vv, &crr) != 0) {
        nas_fail(c, inv, method, "Malformed sector configuration.");
        return;
    }
    if (e->owner != c || e->state != NAS_S_ONLINE) {
        nas_fail(c, inv, method, "Start a session first.");
        return;
    }
    (void)i;
    if (may_share(e)) {
        /* the sector's: every display of it */
        const nas_artcc *a = art(e);
        nas_sectorrec sr;
        const nas_frec *f = nas_frec_get(e, a->id, NAS_FK_ERAM_SECTOR, own_sector(e));
        buf b;
        int rc;
        /* fields a later version added are kept */
        if (f == NULL || nas_read_sectorrec(slice_make((const char *)f->val, f->len), &sr) != 0)
            memset(&sr, 0, sizeof sr);
        sr.vector_minutes = vv;
        sr.crr_color = crr;
        buf_init(&b, 128);
        nas_put_sectorrec(&b, &sr);
        rc = nas_rec_put(e, a->id, NAS_FK_ERAM_SECTOR, own_sector(e), 0, &b);
        buf_free(&b);
        if (rc != 0) {
            nas_fail(c, inv, method, "The configuration could not be kept.");
            return;
        }
        e->eram.have_local = 0;
    } else {
        /* an observer's (or inactive) display: its own */
        e->eram.have_local = 1;
        e->eram.vector_minutes = vv;
        e->eram.crr_color = crr;
    }
    nas_hub_complete_void(c->h, inv);
    resend_config(e, NULL);
}

/* ---- shared records ---------------------------------------------------------------------- */

void nas_eram_frec(nas *e, const nas_frec *r, int del)
{
    const nas_artcc *a = art(e);
    (void)del;
    if (a == NULL || strcmp(r->fac, a->id) != 0)
        return;
    if (!ready(e))
        return;
    switch (r->kind) {
    case NAS_FK_ERAM_SECTOR: resend_config(e, r->key); break;
    case NAS_FK_ERAM_BLOCK: {
        const char *slash = strchr(r->key, '/');
        v2c_aircraft *x = slash != NULL ? nas_find_label(e, slash + 1) : NULL;
        if (is_pilot(x) && x->have_state) {
            push_one(e, x, K_TRK); /* on-frequency marks, cleared point-outs */
            if (own_sector(e) != NULL && (size_t)(slash - r->key) == strlen(own_sector(e)) &&
                strncmp(r->key, own_sector(e), (size_t)(slash - r->key)) == 0)
                push_one(e, x, K_BLK);
        }
        if (slash != NULL && nas_eram_has_record_track(e, slash + 1))
            sync_list_kind(e, L_VTRACKS);
        break;
    }
    case NAS_FK_ERAM_TRK: {
        v2c_aircraft *x = nas_find_label(e, r->key);
        if (!del && is_pilot(x)) { /* its live track goes first */
            push_one(e, x, K_TRK);
            push_one(e, x, K_BLK);
        }
        sync_list_kind(e, L_VTRACKS);
        if (del && is_pilot(x)) {
            push_one(e, x, K_TRK);
            push_one(e, x, K_BLK);
        }
        nas_plan_refresh_label(e, r->key); /* a plan kept for it, or not */
        break;
    }
    case NAS_FK_ERAM_ROUTE: sync_list_kind(e, L_LINES); break;
    case NAS_FK_ERAM_CRR:
        sync_list_kind(e, L_CRR);
        v2c_each(e->c, resend_block, e); /* their CRR group */
        sync_list_kind(e, L_VTRACKS);
        break;
    case NAS_FK_ERAM_QL:
        if (own_sector(e) != NULL && strcmp(r->key, own_sector(e)) == 0) {
            v2c_each(e->c, resend_block, e);
            sync_list_kind(e, L_VTRACKS);
        }
        break;
    case NAS_FK_ERAM_CA: {
        char k[NAS_FREC_KEY_MAX + 1], *slash;
        sync_list_kind(e, L_CONFLICTS);
        copy_str(k, sizeof k, r->key);
        if ((slash = strchr(k, '/')) != NULL) {
            v2c_aircraft *x;
            *slash = '\0';
            if (is_pilot(x = nas_find_label(e, k)))
                push_one(e, x, K_BLK);
            if (is_pilot(x = nas_find_label(e, slash + 1)))
                push_one(e, x, K_BLK);
        }
        break;
    }
    case NAS_FK_NEXRAD: nas_nexrad_changed(e); break;
    default: break;
    }
}

/* ---- automation: coasting tracks, association, route line expiry, conflict alert ---------------- */

static int lost_reason(int why) { return why == V2_UNBIND_LOGOFF || why == V2_UNBIND_KILLED || why == V2_UNBIND_TIMEOUT; }

/* The target of an ERAM sector's track left the network: its track coasts
 * (written by the owner's engine; for an owner without one, the ARTCC's
 * leader). A frozen track stays as it is. */
static void coast_begin(nas *e, v2c_aircraft *a)
{
    const nas_artcc *ar = art(e);
    nas_ac *x = acx(a);
    const nas_pos *p;
    nas_etrkrec r;
    sample s;
    if (ar == NULL || e->self == 0 || e->state != NAS_S_ONLINE || !is_pilot(a) || !owned(x) ||
        !lost_reason(e->unbind_why) || has_etrk(e, a))
        return;
    p = nas_pos_of_t(e, x->trk.owner, a->session, x->trk.owner_label, NULL);
    if (p == NULL || !p->has_eram || !nas_acts_for(e, x->trk.owner))
        return;
    if (take_sample(e, a, &s) != 0) {
        if (!x->eram.have_last)
            return;
        memset(&s, 0, sizeof s);
        s.lat = x->eram.last_lat;
        s.lon = x->eram.last_lon;
        s.has_alt = x->eram.last_alt >= 0;
        s.alt = x->eram.last_alt;
    }
    {
        nas_geo g;
        g.lat = s.lat;
        g.lon = s.lon;
        etrk_from(e, a, NAS_ETRK_COAST, g, &r);
    }
    if (s.has_alt) {
        r.has_alt = 1;
        r.alt_ft = s.alt * 100;
    }
    r.gs_kt = (uint16_t)(s.has_gs && s.gs < 5000 ? s.gs : 0);
    r.trk_deg = s.has_trk ? s.trk : 0.0;
    r.owner = x->trk.owner;
    copy_str(r.owner_label, sizeof r.owner_label, x->trk.owner_label);
    if (etrk_put(e, a->label, r.owner, &r) == 0)
        log_info("nas: %s: %s coasts (its target left)", ar->id, a->label);
}

/* A target back with a coasting track's callsign and assigned code, or
 * an active plan's target near its unassociated track: the owner's engine
 * starts the track on it. */
static void associate(nas *e, v2c_aircraft *a, const char *label, const nas_etrkrec *r)
{
    nas_ac *x = acx(a);
    sample s;
    if (r->owner != e->self || !a->have_state || take_sample(e, a, &s) != 0)
        return;
    if (r->mode == NAS_ETRK_COAST) {
        if (r->code > 07777u || a->m.disc.xpdr_mode == V2_XPDR_STANDBY || a->m.disc.xpdr_code != r->code)
            return;
    } else if (r->mode == NAS_ETRK_UNASSOC) {
        v2_msg m;
        char dep[9] = "";
        if (decode_plan(x, &m) == 0)
            slice_str(dep, sizeof dep, m.u.fp.plan.dep);
        if (x->fp == NULL || !nas_plan_activated(e, a, a->label, dep) ||
            nas_rt_dist(r->lat, r->lon, s.lat, s.lon) > NAS_ERAM_NEAR_NM)
            return;
    } else {
        return;
    }
    if (owned(x) && x->trk.owner != e->self)
        return;
    if (!owned(x) && nas_send_atc_data(e, V2_ATC_INIT_TRACK, a->session, NULL) != 0)
        return;
    if (r->temp_alt > 0 && !(x->have_track && x->trk.temp_alt > 0)) {
        char ft[12];
        (void)nas_dec(ft, sizeof ft, (long long)r->temp_alt * 100, 0);
        (void)nas_send_atc_data(e, V2_ATC_TEMP_ALT, a->session, ft);
    }
    etrk_del(e, label);
    log_info("nas: %s: %s's track is on its target again", art(e)->id, label);
}

/* Records a pass may delete, by key (the walk must not change the list). */
typedef struct {
    size_t n;
    uint8_t kind[64];
    char key[64][NAS_FREC_KEY_MAX + 1];
} dels;

static void dels_add(dels *d, uint8_t kind, const char *key)
{
    if (d->n < 64) {
        d->kind[d->n] = kind;
        copy_str(d->key[d->n++], sizeof d->key[0], key);
    }
}

/* The leader's part: coasting tracks past their time, route lines of
 * sectors whose newest line is older than the display keeps them. */
static void expire(nas *e, dels *d)
{
    const nas_artcc *ar = art(e);
    uint32_t now = nas_net_ms(e);
    size_t i, j;
    nas_erouterec *r = malloc(sizeof *r);
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *f = nas_frec_at(e, i);
        if (strcmp(f->fac, ar->id) != 0)
            continue;
        if (f->kind == NAS_FK_ERAM_TRK) {
            nas_etrkrec t;
            if (nas_read_etrkrec(slice_make((const char *)f->val, f->len), &t) == 0 && t.mode == NAS_ETRK_COAST &&
                (uint32_t)(now - t.start_ms) >= coast_ms(e))
                dels_add(d, f->kind, f->key);
        } else if (f->kind == NAS_FK_ERAM_ROUTE && r != NULL) {
            const char *slash = strchr(f->key, '/');
            uint32_t newest = 0;
            int have = 0;
            size_t sn;
            if (slash == NULL)
                continue;
            sn = (size_t)(slash - f->key) + 1u;
            for (j = 0; j < nas_frec_count(e); j++) {
                const nas_frec *g = nas_frec_at(e, j);
                if (g->kind == NAS_FK_ERAM_ROUTE && strcmp(g->fac, ar->id) == 0 && strncmp(g->key, f->key, sn) == 0 &&
                    nas_read_erouterec(slice_make((const char *)g->val, g->len), r) == 0 &&
                    (!have || (int32_t)(r->added_ms - newest) > 0)) {
                    newest = r->added_ms;
                    have = 1;
                }
            }
            if (have && (uint32_t)(now - newest) >= route_ms(e) + NAS_ERAM_ROUTE_GRACE_MS)
                dels_add(d, f->kind, f->key);
        }
    }
    free(r);
}

/* ---- conflict alert (the ARTCC's leader, every NAS_ERAM_CA_MS) ---- */

typedef struct {
    v2c_aircraft *a;
    nas_eca_ac c;
    int owned_here, tracked, reduced;
} ca_ent;

typedef struct {
    nas *e;
    ca_ent *v;
    size_t n, cap;
} ca_ctx;

/* Is a track owned by a controller of this ARTCC? */
static int owned_here(nas *e, const v2c_aircraft *a)
{
    const nas_ac *x = acx(a);
    const nas_pos *p;
    if (!owned(x))
        return 0;
    p = nas_pos_of_t(e, x->trk.owner, a->session, x->trk.owner_label, NULL);
    return p != NULL;
}

static void ca_collect(void *ctx, v2c_aircraft *a)
{
    ca_ctx *k = ctx;
    nas *e = k->e;
    nas_ac *x;
    const nas_artcc *ar = art(e);
    sample s;
    ca_ent *c;
    if (!is_pilot(a) || take_sample(e, a, &s) != 0 || !s.has_alt || s.alt * 100 < ca_floor(e))
        return; /* Mode C targets above the floor */
    x = acx(a);
    if (k->n == k->cap) {
        size_t nc = k->cap ? k->cap * 2u : 64u;
        ca_ent *v = realloc(k->v, nc * sizeof *v);
        if (v == NULL)
            return;
        k->v = v;
        k->cap = nc;
    }
    c = &k->v[k->n++];
    memset(c, 0, sizeof *c);
    c->a = a;
    c->c.lat = s.lat;
    c->c.lon = s.lon;
    c->c.alt_ft = s.alt * 100;
    c->c.gs_kt = s.has_gs ? s.gs : 0;
    c->c.trk_deg = s.has_trk ? s.trk : 0.0;
    c->c.vs_fpm = s.has_vs ? s.vs : 0;
    c->c.db_alt_ft = x->have_track && x->trk.temp_alt > 0 ? (int)x->trk.temp_alt : (int)assigned_ft(x);
    c->owned_here = owned_here(e, a);
    c->tracked = owned(x);
    c->reduced = nas_eram_reduced(ar->asr, ar->nasr, s.lat, s.lon, s.alt * 100);
}

static void ca_key(const v2c_aircraft *a, const v2c_aircraft *b, char key[NAS_FREC_KEY_MAX + 1])
{
    const char *x = strcmp(a->label, b->label) < 0 ? a->label : b->label;
    const char *y = x == a->label ? b->label : a->label;
    nas_cat(key, NAS_FREC_KEY_MAX + 1, x, "/", y, (const char *)NULL);
}

static void ca_pass(nas *e)
{
    const nas_artcc *ar = art(e);
    ca_ctx k;
    size_t i, j, nkeys = 0;
    char (*keys)[NAS_FREC_KEY_MAX + 1] = NULL;
    dels d;
    memset(&k, 0, sizeof k);
    k.e = e;
    v2c_each(e->c, ca_collect, &k);
    for (i = 0; i < k.n; i++)
        for (j = i + 1u; j < k.n; j++) {
            const ca_ent *p = &k.v[i], *q = &k.v[j];
            double lateral;
            char key[NAS_FREC_KEY_MAX + 1];
            if (!p->owned_here && !q->owned_here)
                continue; /* one of them is this ARTCC's */
            if (nas_rt_dist(p->c.lat, p->c.lon, q->c.lat, q->c.lon) > 80.0)
                continue; /* four minutes apart at any speed it could close */
            lateral = p->reduced && q->reduced ? NAS_ECA_REDUCED_NM : NAS_ECA_LATERAL_NM;
            if (!nas_eca_conflict(&p->c, &q->c, lateral, NAS_ECA_LOOKAHEAD_S))
                continue;
            ca_key(p->a, q->a, key);
            if (nkeys % 32u == 0) {
                char(*nk)[NAS_FREC_KEY_MAX + 1] = realloc(keys, (nkeys + 32u) * sizeof *keys);
                if (nk == NULL)
                    continue;
                keys = nk;
            }
            copy_str(keys[nkeys++], sizeof keys[0], key);
            if (nas_frec_get(e, ar->id, NAS_FK_ERAM_CA, key) == NULL) {
                nas_carec c;
                buf b;
                memset(&c, 0, sizeof c);
                copy_str(c.a, sizeof c.a, strcmp(p->a->label, q->a->label) < 0 ? p->a->label : q->a->label);
                copy_str(c.b, sizeof c.b, strcmp(p->a->label, q->a->label) < 0 ? q->a->label : p->a->label);
                c.since_ms = nas_net_ms(e);
                buf_init(&b, 128);
                nas_put_carec(&b, &c);
                (void)nas_rec_put(e, ar->id, NAS_FK_ERAM_CA, key, p->a->session, &b);
                buf_free(&b);
            }
        }
    /* pairs no longer in conflict (or gone) */
    memset(&d, 0, sizeof d);
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *f = nas_frec_at(e, i);
        int live = 0;
        if (f->kind != NAS_FK_ERAM_CA || strcmp(f->fac, ar->id) != 0)
            continue;
        for (j = 0; j < nkeys && !live; j++)
            live = strcmp(keys[j], f->key) == 0;
        if (!live)
            dels_add(&d, f->kind, f->key);
    }
    for (i = 0; i < d.n; i++)
        nas_frec_del(e, ar->id, d.kind[i], d.key[i]);
    free(keys);
    free(k.v);
}

typedef struct {
    nas *e;
    size_t n;
    char label[64][NAS_FREC_KEY_MAX + 1];
} assoc_ctx;

static void auto_pass(nas *e)
{
    const nas_artcc *ar = art(e);
    size_t i;
    dels d;
    if (ar == NULL || e->c == NULL || e->self == 0 || e->state != NAS_S_ONLINE)
        return;
    /* record tracks back on their targets (the owner's engine) */
    memset(&d, 0, sizeof d);
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *f = nas_frec_at(e, i);
        nas_etrkrec r;
        if (f->kind == NAS_FK_ERAM_TRK && strcmp(f->fac, ar->id) == 0 &&
            nas_read_etrkrec(slice_make((const char *)f->val, f->len), &r) == 0 && r.owner == e->self &&
            r.mode != NAS_ETRK_FROZEN)
            dels_add(&d, f->kind, f->key);
    }
    for (i = 0; i < d.n; i++) {
        nas_etrkrec r;
        v2c_aircraft *a = nas_find_label(e, d.key[i]);
        if (is_pilot(a) && etrk_get(e, d.key[i], &r))
            associate(e, a, d.key[i], &r);
    }
    if (nas_artcc_leader(e) == e->self) {
        memset(&d, 0, sizeof d);
        expire(e, &d);
        for (i = 0; i < d.n; i++)
            nas_frec_del(e, ar->id, d.kind[i], d.key[i]);
        if (e->eram.next_ca == 0 || e->now >= e->eram.next_ca) {
            ca_pass(e);
            e->eram.next_ca = e->now + (uint64_t)ca_ms(e) * 1000u;
        }
    } else {
        e->eram.next_ca = 0;
    }
    /* route lines time out on the displays */
    sync_list_kind(e, L_LINES);
    for (i = 0; i < NAS_ERAM_LOCAL_LINES; i++) {
        nas_erouterec *l = e->eram.local_line[i];
        if (l != NULL && (uint32_t)(nas_net_ms(e) - l->added_ms) >= route_ms(e) + NAS_ERAM_ROUTE_GRACE_MS) {
            free(l);
            e->eram.local_line[i] = NULL;
        }
    }
}

int nas_eram_has_record_track(nas *e, const char *label)
{
    nas_etrkrec r;
    return etrk_get(e, label, &r);
}

/* ---- CRR groups by hub call ---- */

void nas_eram_crr_call(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r)
{
    char label[16], key[NAS_FREC_KEY_MAX + 1];
    int64_t color = -1;
    nas_ecrrrec g;
    int set = strcmp(method, "SetEramCrrGroupColor") == 0;
    if (mp_read_cstr(r, label, sizeof label) != 0 || (set && nas_read_crr_color(r, &color) != 0)) {
        nas_fail(c, inv, method, "Malformed request.");
        return;
    }
    if (e->owner != c || e->state != NAS_S_ONLINE) {
        nas_fail(c, inv, method, "Start a session first.");
        return;
    }
    if (!may_share(e)) {
        nas_fail(c, inv, method, own_sector(e) == NULL ? "No ERAM sector." : "Activate the session first.");
        return;
    }
    if (!crr_get(e, label, &g, key)) {
        nas_fail(c, inv, method, "No such CRR group.");
        return;
    }
    if (set) {
        g.color = (uint8_t)color;
    } else if (g.n > 0) {
        g.n = 0; /* its aircraft leave it */
    } else {
        nas_frec_del(e, art(e)->id, NAS_FK_ERAM_CRR, key);
        nas_hub_complete_void(c->h, inv);
        return;
    }
    if (crr_put(e, key, &g) != 0) {
        nas_fail(c, inv, method, "The group could not be changed.");
        return;
    }
    nas_hub_complete_void(c->h, inv);
}

/* ---- NEXRAD -------------------------------------------------------------------------------------- */

/* The weather picture of a facility's ARTCC, as the server publishes it
 * (writer 0) in NEXRAD records: "head" (the picture: top-left corner, size
 * in pixels, length, checksum, number of chunks) and "c0", "c1", ... (the
 * PNG bytes). 0 with the picture in out (len 0: none), or -1 while it is
 * incomplete. */
static int nexrad_get(nas *e, const char *topic_fac, buf *out, double *top, double *left, int *w, int *h)
{
    const nas_artcc *a = art(e);
    const char *fac = a != NULL && nas_artcc_facility(a, topic_fac) >= 0 ? a->id : topic_fac;
    const nas_frec *f = nas_frec_get(e, fac, NAS_FK_NEXRAD, "head");
    nas_nexrad_head hd;
    uint32_t i;
    *top = *left = 0.0;
    *w = *h = 0;
    if (f == NULL || f->writer != 0)
        return 0; /* only the server's */
    if (nas_read_nexrad_head(slice_make((const char *)f->val, f->len), &hd) != 0)
        return 0;
    for (i = 0; i < hd.nchunks; i++) {
        char key[16], d[12];
        const nas_frec *c;
        slice data;
        uint32_t sig;
        (void)nas_dec(d, sizeof d, (long long)i, 0);
        nas_cat(key, sizeof key, "c", d, (const char *)NULL);
        if ((c = nas_frec_get(e, fac, NAS_FK_NEXRAD, key)) == NULL || c->writer != 0 ||
            nas_read_nexrad_chunk(slice_make((const char *)c->val, c->len), &sig, &data) != 0 || sig != hd.sig) {
            buf_reset(out);
            return -1;
        }
        buf_put(out, data.p, data.n);
    }
    if (out->err || out->len != hd.len || nas_nexrad_sig((const uint8_t *)out->p, out->len) != hd.sig) {
        buf_reset(out);
        return -1;
    }
    *top = hd.top;
    *left = hd.left;
    *w = (int)hd.width;
    *h = (int)hd.height;
    return 0;
}

static void send_nexrad(nas *e, nas_conn *c, const nas_topic *t)
{
    buf png;
    double top, left;
    int w, h;
    buf *b;
    buf_init(&png, 1u << 16);
    if (nexrad_get(e, t->facility, &png, &top, &left, &w, &h) != 0) {
        buf_free(&png);
        return; /* the rest is on its way */
    }
    b = nas_call(c, "ReceiveNexradData", 2);
    nas_topic_put(b, t);
    nas_put_nexrad(b, (const uint8_t *)png.p, png.len, top, left, w, h);
    nas_call_send(c);
    buf_free(&png);
}

void nas_push_nexrad(nas *e, nas_conn *c, const nas_topic *t)
{
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner)
        return;
    send_nexrad(e, c, t);
}

void nas_nexrad_changed(nas *e)
{
    nas_conn *c = e->owner;
    size_t i;
    if (!ready(e))
        return;
    for (i = 0; i < c->nsubs; i++)
        if (strcmp(c->subs[i].category, "NexradData") == 0)
            send_nexrad(e, c, &c->subs[i]);
}
