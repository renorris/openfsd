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

#define NAS_ERAM_SWEEP_US 12000000ull     /* one radar sweep */
#define NAS_ERAM_RECENT_MS 60000u         /* how long a completed handoff shows */
#define NAS_ERAM_FREQS 8                  /* on-frequency sectors shown per track */
#define CM_PER_100FT 3048.0
#define CMS_PER_KT 51.4444
#define FPM_PER_CMS 1.9685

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
        s->symbol = x->fp != NULL ? NAS_ESYM_CORR_PRIMARY : NAS_ESYM_PRIMARY;
    } else {
        s->has_alt = 1;
        s->alt = (int)floor((double)p.alt / CM_PER_100FT + 0.5);
        s->has_beacon = 1;
        s->beacon = nas_code_decimal(d->xpdr_code);
        s->spc = is_spc(d->xpdr_code);
        s->symbol = d->xpdr_mode == V2_XPDR_IDENT ? NAS_ESYM_IDENT
                    : x->fp != NULL               ? NAS_ESYM_CORR_BEACON
                                                  : NAS_ESYM_BEACON;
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

static int owned(const nas_ac *x) { return x->have_track && x->trk.owner != 0; }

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
static int block_format_of(nas *e, const nas_ac *x, const nas_blockrec *blk)
{
    if (!owned(x) || x->fp == NULL)
        return NAS_EDB_UNPAIRED_LDB;
    if (nas_mine(e, x->trk.owner, x->session) || nas_mine(e, x->trk.handoff_to, 0) || pending_po_to_me(e, x, blk) ||
        (blk->fdb_owner != 0 && blk->fdb_owner == x->trk.owner))
        return NAS_EDB_FDB;
    return NAS_EDB_PAIRED_LDB;
}

static int block_format(nas *e, const v2c_aircraft *a)
{
    nas_blockrec blk;
    blk_view(e, a, &blk);
    return block_format_of(e, acx(a), &blk);
}

static void fill_block(nas *e, const v2c_aircraft *a, nas_eram_block *d)
{
    const nas_ac *x = acx(a);
    nas_blockrec blk;
    blk_view(e, a, &blk);
    memset(d, 0, sizeof *d);
    d->id = x->name;
    d->aircraft_id = x->name;
    d->format = block_format_of(e, x, &blk);
    d->leader = blk.leader > 0 ? blk.leader : NAS_ERAM_LEADER_DEFAULT;
    d->length = blk.length >= 0 ? blk.length : NAS_ERAM_LENGTH_DEFAULT;
    d->suppress_4th = blk.hsf_off;
    d->dwell = blk.dwell;
}

/* Does the client get this kind for a? */
static int wants(nas *e, v2c_aircraft *a, int k)
{
    (void)e;
    if (!is_pilot(a) || !a->have_state)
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
        fill_block(e, a, &d);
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
void nas_eram_push_tracks(nas *e, nas_conn *c, const nas_topic *t) { push_topic(e, c, t, K_TRK); }
void nas_eram_push_blocks(nas *e, nas_conn *c, const nas_topic *t) { push_topic(e, c, t, K_BLK); }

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
    e->eram.next_sweep = 0;
    e->eram.have_local = 0;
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

static uint64_t v_poll(nas *e, uint64_t now)
{
    if (e->c == NULL)
        return UINT64_MAX;
    if (e->eram.next_sweep == 0 || now >= e->eram.next_sweep) {
        e->now = now;
        if (e->eram.next_sweep != 0)
            sweep(e);
        e->eram.next_sweep = now + NAS_ERAM_SWEEP_US;
    }
    return e->eram.next_sweep;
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

static void v_unbind(nas *e, v2c_aircraft *a)
{
    if (is_pilot(a))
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
    (void)before;
    (void)update_reached(e, a);
    push_one(e, a, K_TRK);
    push_one(e, a, K_BLK);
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
static void v_session(nas *e)
{
    if (ready(e))
        v2c_each(e->c, resend, e);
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

/* Who works an ERAM sector of this ARTCC. */
typedef struct {
    nas *e;
    const char *sector;
    uint64_t found;
} sector_ctx;

static void sector_one(void *ctx, v2c_aircraft *c)
{
    sector_ctx *s = ctx;
    const nas_artcc *a = art(s->e);
    uint32_t f = nas_atc_freq(c);
    const nas_pos *p;
    if (s->found != 0 || f == 0)
        return;
    p = nas_artcc_by_callsign(a, c->label, f);
    if (p != NULL && p->has_eram && ieq(p->eram_sector, s->sector))
        s->found = c->session;
}

/* The session behind a sector typed in a message: an ERAM sector ("02",
 * or with this ARTCC's letter "S02"), a STARS TCP ("1A") or a controller's
 * callsign. *known 0: the text names none of them. */
static uint64_t sector_session(nas *e, const char *text, int *known)
{
    const nas_artcc *a = art(e);
    const char *sec = text;
    size_t i, nn;
    *known = 0;
    if (a == NULL)
        return 0;
    nn = strlen(a->nas_id);
    if (nn > 0 && strncmp(text, a->nas_id, nn) == 0 && text[nn] >= '0' && text[nn] <= '9')
        sec = text + nn;
    for (i = 0; i < a->npos; i++)
        if (a->pos[i].has_eram && ieq(a->pos[i].eram_sector, sec)) {
            sector_ctx s;
            *known = 1;
            if (own_sector(e) != NULL && ieq(own_sector(e), sec))
                return me(e);
            s.e = e;
            s.sector = sec;
            s.found = 0;
            if (e->c != NULL)
                v2c_each(e->c, sector_one, &s);
            return s.found;
        }
    for (i = 0; i < a->ntcp; i++) {
        char t[24];
        nas_tcp_text(&a->tcp[i], t);
        if (ieq(t, text)) {
            *known = 1;
            return nas_stars_tcp_session(e, (int)i);
        }
    }
    {
        uint64_t s = nas_atc_named(e, text);
        *known = s != 0;
        return s;
    }
}

static const char *sent(int rc) { return rc == 0 ? NULL : "NOT CONNECTED"; }

static const char *what(msg_ctx *k, const char *desc)
{
    nas_cat(k->what, sizeof k->what, desc, " ", k->x->name, (const char *)NULL);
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

static const char *to_sector(msg_ctx *k, uint64_t *to)
{
    int known;
    *to = sector_session(k->e, k->cmd.sector, &known);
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
    const char *err = to_sector(k, &to);
    if (err)
        return err;
    if (!ours(k))
        return "TRACK NOT OWNED";
    if (k->x->trk.handoff_to == to)
        return what(k, "HANDOFF");
    if (take_from_coworker(k) != 0 || sent(nas_send_handoff(k->e, V2_HANDOFF_REQUEST, to, k->a->session)))
        return "NOT CONNECTED";
    return what(k, "HANDOFF");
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
    if (owned(x) && x->fp != NULL && !ours(k)) {
        nas_blockrec r;
        blk_begin(k->e, k->a, &r);
        r.fdb_owner = r.fdb_owner != 0 && r.fdb_owner == x->trk.owner ? 0 : x->trk.owner;
        if (blk_end(k->e, k->a, &r) != 0)
            return "NOT CONNECTED";
        push_one(k->e, k->a, K_BLK);
        return what(k, r.fdb_owner ? "FDB" : "LDB");
    }
    return what(k, "NO CHANGE");
}

static void feet(char *out, size_t cap, int hundreds) { (void)nas_dec(out, cap, (long long)hundreds * 100, 0); }

static const char *m_assigned(msg_ctx *k)
{
    char ft[12], alt[16], h[4];
    if (k->x->fp == NULL)
        return "NO FLIGHT PLAN";
    feet(ft, sizeof ft, k->cmd.alt);
    (void)nas_dec(h, sizeof h, k->cmd.alt, 3);
    if (k->cmd.alt_kind == NAS_EA_VFR || k->cmd.alt_kind == NAS_EA_OTP)
        nas_cat(alt, sizeof alt, k->cmd.alt_kind == NAS_EA_VFR ? "VFR/" : "OTP/", h, (const char *)NULL);
    else if (k->cmd.alt >= 180)
        nas_cat(alt, sizeof alt, "FL", h, (const char *)NULL);
    else
        copy_str(alt, sizeof alt, ft);
    if (sent(nas_send_atc_data(k->e, V2_ATC_FINAL_ALT, k->a->session, ft)))
        return "NOT CONNECTED";
    if (nas_amend_altitude(k->e, k->a, alt) != 0)
        return "AMENDMENT REJECTED";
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

static const char *m_interim(msg_ctx *k)
{
    char ft[12];
    switch (k->cmd.alt_kind) {
    case NAS_EA_LOCAL:
        if (trk_set(k, T_LOCAL, (int16_t)(k->cmd.has_alt ? k->cmd.alt : -1)) != 0)
            return "NOT CONNECTED";
        return what(k, "LOCAL INTERIM ALT");
    case NAS_EA_PROC:
        if (trk_set(k, T_PROC, (int16_t)(k->cmd.has_alt ? k->cmd.alt : -1)) != 0)
            return "NOT CONNECTED";
        return what(k, "PROCEDURE ALT");
    default:
        ft[0] = '\0';
        if (k->cmd.has_alt)
            feet(ft, sizeof ft, k->cmd.alt);
        if (sent(nas_send_atc_data(k->e, V2_ATC_TEMP_ALT, k->a->session, ft)))
            return "NOT CONNECTED";
        return what(k, "INTERIM ALT");
    }
}

static const char *m_reported(msg_ctx *k)
{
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
    const char *err = to_sector(k, &to);
    if (err)
        return err;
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

static const char *m_po_ack(msg_ctx *k)
{
    const v2_track_po *po = NULL;
    uint8_t i;
    if (k->cmd.po_id[0]) {
        po = po_by_id(k->x, k->cmd.po_id);
    } else {
        for (i = k->x->have_track ? k->x->trk.npo : 0; i-- > 0;)
            if (nas_mine(k->e, k->x->trk.po[i].to, 0) && k->x->trk.po[i].status == V2_PO_PENDING) {
                po = &k->x->trk.po[i];
                break;
            }
    }
    if (po == NULL || !nas_mine(k->e, po->to, 0))
        return "NO POINT OUT";
    if (po->status != V2_PO_ACCEPTED &&
        sent(nas_send_atc_data_to(k->e, V2_ATC_POINTOUT_ACCEPT, po->from, k->a->session, NULL)))
        return "NOT CONNECTED";
    return what(k, "POINT OUT ACK");
}

static const char *m_track_start(msg_ctx *k)
{
    if (ours(k))
        return what(k, "TRACK START");
    if (owned(k->x))
        return "TRACK OWNED";
    if (sent(nas_send_atc_data(k->e, V2_ATC_INIT_TRACK, k->a->session, NULL)))
        return "NOT CONNECTED";
    return what(k, "TRACK START");
}

static const char *m_track_drop(msg_ctx *k)
{
    if (!ours(k))
        return "TRACK NOT OWNED";
    if (take_from_coworker(k) != 0 || sent(nas_send_atc_data(k->e, V2_ATC_DROP_TRACK, k->a->session, NULL)))
        return "NOT CONNECTED";
    return what(k, "TRACK DROP");
}

static void slice_str(char *out, size_t cap, slice s)
{
    size_t n = s.n < cap - 1u ? s.n : cap - 1u;
    memcpy(out, s.p, n);
    out[n] = '\0';
}

/* A flight plan readout: the flight, its route, its remarks. */
static const char *m_readout(msg_ctx *k)
{
    nas_ac *x = k->x;
    v2_msg m;
    nas_equip q;
    char eq[65], dep[9], dest[9], alt[17], tas[9], etd[9], code[8] = "----", route[600], rmk[400];
    if (decode_plan(x, &m) != 0)
        return "NO FLIGHT PLAN";
    slice_str(eq, sizeof eq, m.u.fp.plan.aircraft);
    slice_str(dep, sizeof dep, m.u.fp.plan.dep);
    slice_str(dest, sizeof dest, m.u.fp.plan.dest);
    slice_str(alt, sizeof alt, m.u.fp.plan.alt);
    slice_str(tas, sizeof tas, m.u.fp.plan.tas);
    slice_str(etd, sizeof etd, m.u.fp.plan.dep_time);
    slice_str(route, sizeof route, m.u.fp.plan.route);
    slice_str(rmk, sizeof rmk, m.u.fp.plan.remarks);
    nas_equip_parse(eq, &q);
    if (x->have_track && x->trk.beacon <= 07777u)
        (void)nas_dec(code, sizeof code, nas_code_decimal(x->trk.beacon), 4);
    {
        char type[24];
        nas_alt pa;
        char ah[8] = "";
        nas_alt_parse(alt, &pa);
        if (pa.has_alt)
            (void)nas_dec(ah, sizeof ah, pa.alt, 3);
        if (q.faa_suffix[0])
            nas_cat(type, sizeof type, q.type, "/", q.faa_suffix, (const char *)NULL);
        else
            copy_str(type, sizeof type, q.type);
        nas_cat(k->response, sizeof k->response, x->name, " ", x->ecid, " ", type, " ", code, " ", tas, " ", dep, " P",
                etd, " ", ah[0] ? ah : alt, "\n", dep, " ", route, " ", dest, rmk[0] ? "\n" : "", rmk,
                (const char *)NULL);
    }
    return what(k, "FLIGHT PLAN READOUT");
}

static const char *m_beacon(msg_ctx *k)
{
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

static const char *run_one(msg_ctx *k);

/* QQ takes several flights separated by '/': every one must be there; the
 * first refusal stops the rest. */
#define MULTI_FLIDS 8
static const char *run_multi(msg_ctx *k)
{
    char all[sizeof k->cmd.flid], ids[MULTI_FLIDS][sizeof k->cmd.flid];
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
    }
    return err;
}

static const char *run(msg_ctx *k, const nas_eram_msg *msg)
{
    nas_eram_parse(msg, &k->cmd);
    if (k->cmd.kind == NAS_EM_BAD)
        return k->cmd.err;
    if (k->cmd.kind == NAS_EM_UNSUPPORTED)
        return "FUNCTION NOT AVAILABLE";
    if (k->cmd.kind == NAS_EM_DM)
        return gate(k) != NULL ? gate(k) : m_dm(k);
    if (k->cmd.kind == NAS_EM_INTERIM && !k->cmd.flid_pick && strchr(k->cmd.flid, '/') != NULL)
        return run_multi(k);
    return run_one(k);
}

static const char *run_one(msg_ctx *k)
{
    k->a = find_flid(k->e, k->cmd.flid, k->cmd.flid_pick);
    if (k->a == NULL)
        return "FLID NOT FOUND";
    k->x = acx(k->a);
    init_ac(k->x);
    switch (k->cmd.kind) {
    case NAS_EM_PICK:
    case NAS_EM_READOUT:
    case NAS_EM_LEADER:
    case NAS_EM_HSF_TOGGLE: break; /* the display's own: allowed to anyone */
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
    case NAS_EM_TRACK_START: return m_track_start(k);
    case NAS_EM_TRACK_DROP: return m_track_drop(k);
    case NAS_EM_READOUT: return m_readout(k);
    case NAS_EM_BEACON: return m_beacon(k);
    case NAS_EM_ON_FREQ: return m_on_freq(k);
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
    if (r->kind == NAS_FK_ERAM_SECTOR) {
        resend_config(e, r->key);
    } else if (r->kind == NAS_FK_ERAM_BLOCK) {
        const char *slash = strchr(r->key, '/');
        v2c_aircraft *x = slash != NULL ? nas_find_label(e, slash + 1) : NULL;
        if (is_pilot(x) && x->have_state) {
            push_one(e, x, K_TRK); /* on-frequency marks, cleared point-outs */
            if (own_sector(e) != NULL && (size_t)(slash - r->key) == strlen(own_sector(e)) &&
                strncmp(r->key, own_sector(e), (size_t)(slash - r->key)) == 0)
                push_one(e, x, K_BLK);
        }
    }
}
