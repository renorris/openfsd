/* SPDX-FileCopyrightText: 2026 Reese Norris */
/* SPDX-License-Identifier: MIT */

/* The tower displays: ASDE-X and Saab SAID (surface targets and their
 * tracks, data block edits, tags, suspended and coasting tracks, temporary
 * data and its sets, the ASDE-X safety logic configuration), the tower cab
 * view, and the ground targets radar displays draw for aircraft on the
 * ground.
 *
 * Who is shown comes from the facility data: surface targets are pilots
 * within the facility's visibility range of the tower and below its ceiling
 * above the field (SAID: NAS_SAID_RANGE_NM and NAS_SAID_CEILING_FT); the
 * tower cab shows pilots within NAS_CAB_RANGE_NM and below its ceiling;
 * ground targets are pilots in view on the ground. The field elevation is
 * learned from aircraft on the ground near the tower.
 *
 * Each target has one track per surface display, associated when it has a
 * flight plan (or squawks the code assigned to it). Scratchpads 1 and 2 are
 * the target's shared scratchpads (v2 ATC_DATA, so every controller client
 * sees them). What controllers do to a track (tags, suspensions, the data
 * block fields typed by hand, alert inhibits), temporary data, its sets and
 * the safety logic configuration are facility records (frec.c), shared
 * with every controller of the facility. A track whose target goes away
 * (logs off, leaves the range) coasts for NAS_COAST_US, then is deleted;
 * one that climbs above the ceiling is deleted at once.
 *
 * Records reach the client over the hub when they appear or change; once a
 * sweep (NAS_TOWER_SWEEP_US) known ones get a new position over the UDP
 * side channel when the client registered it (else the hub).
 */
#include "nas/internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "core/log.h"

#define NAS_TOWER_SWEEP_US 1000000ull   /* surface radar update */
#define NAS_COAST_US 30000000ull        /* how long a lost track coasts */
#define NAS_CAB_RANGE_NM 20.0           /* tower cab visibility */
#define NAS_SAID_RANGE_NM 15.0          /* SAID targets: within this of the tower */
#define NAS_SAID_CEILING_FT 1500.0      /* and this height above the field */
#define CM_PER_FT 30.48
#define CMS_PER_KT 51.4444

enum { K_CAB, K_ATGT, K_ATRK, K_GND, K_STGT, K_STRK, K_N };

static const char *const CAT[K_N] = {"TowerCabAircraft", "AsdexTargets", "AsdexTracks", "GroundTargets",
                                     "SaabSaidTargets", "SaabSaidTracks"};
static const char *const RECV[K_N] = {"ReceiveTowerCabAircrafts", "ReceiveAsdexTargets", "ReceiveAsdexTracks",
                                      "ReceiveGroundTargets", "ReceiveSaabSaidTargets", "ReceiveSaabSaidTracks"};
static const char *const DEL[K_N] = {"DeleteTowerCabAircrafts", "DeleteAsdexTargets", "DeleteAsdexTracks",
                                     "DeleteGroundTargets", "DeleteSaabSaidTargets", "DeleteSaabSaidTracks"};
static const int TOPIC_NUM[K_N] = {NAS_TOPIC_TOWER_CAB, NAS_TOPIC_ASDEX_TARGETS, NAS_TOPIC_ASDEX_TRACKS,
                                   NAS_TOPIC_GROUND_TARGETS, NAS_TOPIC_SAID_TARGETS, NAS_TOPIC_SAID_TRACKS};
static const int ENTITY_NUM[K_N] = {NAS_ENTITY_TOWER_CAB, NAS_ENTITY_ASDEX_TARGET, NAS_ENTITY_ASDEX_TRACK,
                                    NAS_ENTITY_GROUND_TARGET, NAS_ENTITY_SAID_TARGET, NAS_ENTITY_SAID_TRACK};

/* The two surface displays: what each calls its topics and records. */
enum { SYS_ASDEX, SYS_SAID, SYS_N };
typedef struct {
    int ktgt, ktrk;
    const char *cat_temp, *cat_sets, *recv_temp, *del_temp, *recv_sets, *del_sets;
    uint8_t fk_annot, fk_temp, fk_set;
} sys_desc;
static const sys_desc SYS[SYS_N] = {
    {K_ATGT, K_ATRK, "AsdexTempData", "AsdexTempDataPresets", "ReceiveAsdexTempDatas", "DeleteAsdexTempDatas",
     "ReceiveAsdexTempDataPresets", "DeleteAsdexTempDataPresets", NAS_FK_ASDEX_ANNOT, NAS_FK_ASDEX_TEMP,
     NAS_FK_ASDEX_SET},
    {K_STGT, K_STRK, "SaabSaidTempData", "SaabSaidTempDataPresets", "ReceiveSaabSaidTempDatas",
     "DeleteSaabSaidTempDatas", "ReceiveSaabSaidTempDataPresets", "DeleteSaabSaidTempDataPresets", NAS_FK_SAID_ANNOT,
     NAS_FK_SAID_TEMP, NAS_FK_SAID_SET},
};

static int sys_of(int k) { return k == K_STGT || k == K_STRK ? SYS_SAID : SYS_ASDEX; }
static int is_track(int k) { return k == K_ATRK || k == K_STRK; }

#define CAT_SAFETY "AsdexSafetyLogicConfiguration"
#define CAT_HOLD "AsdexHoldBars"


/* ---- lookups --------------------------------------------------------------------------- */

static nas_ac *acx(const v2c_aircraft *a) { return a ? (nas_ac *)a->user : NULL; }
static const nas_artcc *art(const nas *e) { return e->artcc_i >= 0 ? &e->artcc[e->artcc_i] : NULL; }
static int is_pilot(const v2c_aircraft *a) { return a != NULL && a->kind == V2_ROLE_PILOT && acx(a) != NULL; }
static int ready(nas *e) { return nas_can_call(e->owner) && e->state == NAS_S_ONLINE && e->c != NULL; }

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

/* The slot of a facility id: found, or (add) a free one; -1 none. */
static int slot_of(nas *e, const char *id, int add)
{
    int i, fr = -1;
    if (id == NULL || id[0] == '\0')
        return -1;
    for (i = 0; i < NAS_TWR_SLOTS; i++) {
        if (strcmp(e->tower.slot[i].id, id) == 0)
            return i;
        if (fr < 0 && e->tower.slot[i].id[0] == '\0')
            fr = i;
    }
    if (!add || fr < 0 || art(e) == NULL || nas_artcc_facility(art(e), id) < 0)
        return -1;
    copy_str(e->tower.slot[fr].id, sizeof e->tower.slot[fr].id, id);
    e->tower.slot[fr].have_field = 0;
    return fr;
}

/* The facility behind a slot (NULL: not a facility of this ARTCC). */
static const nas_fac *slot_fac(nas *e, int slot, int *fi)
{
    const nas_artcc *a = art(e);
    int i = a != NULL && slot >= 0 ? nas_artcc_facility(a, e->tower.slot[slot].id) : -1;
    if (fi)
        *fi = i;
    return i >= 0 ? &a->fac[i] : NULL;
}

/* Where a surface display of f looks from: 0, or -1 (f has none). */
static int sys_tower(const nas_fac *f, int sys, nas_geo *out)
{
    if (f == NULL)
        return -1;
    if (sys == SYS_SAID) {
        if (!f->has_said)
            return -1;
        *out = f->said_tower;
        return 0;
    }
    if (!f->has_asdex || !f->has_tower)
        return -1;
    *out = f->tower;
    return 0;
}

static uint64_t hex_id(const char *s)
{
    uint64_t v = 0;
    int n = 0;
    for (; *s && n < 16; s++, n++) {
        char c = *s;
        unsigned d;
        if (c >= '0' && c <= '9')
            d = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f')
            d = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            d = (unsigned)(c - 'A' + 10);
        else
            return 0;
        v = v << 4 | d;
    }
    return *s ? 0 : v;
}

/* ---- shared state ------------------------------------------------------------------------- */

/* What the facility's controllers did to target's track. */
static void annot_of(nas *e, int sys, int slot, uint64_t target, nas_tower_annot *out)
{
    char key[17];
    const nas_frec *r;
    nas_hex64(key, target);
    r = slot >= 0 ? nas_frec_get(e, e->tower.slot[slot].id, SYS[sys].fk_annot, key) : NULL;
    if (r == NULL || nas_read_tower_annot(slice_make((const char *)r->val, r->len), out) != 0)
        nas_tower_annot_init(out);
}

static int annot_put(nas *e, int sys, int slot, uint64_t target, const nas_tower_annot *an)
{
    char key[17];
    buf b;
    int rc;
    nas_hex64(key, target);
    if (nas_tower_annot_empty(an)) {
        if (nas_frec_get(e, e->tower.slot[slot].id, SYS[sys].fk_annot, key) != NULL)
            nas_frec_del(e, e->tower.slot[slot].id, SYS[sys].fk_annot, key);
        return 0;
    }
    buf_init(&b, 256);
    nas_put_tower_annot(&b, an);
    rc = b.err ? -1 : nas_frec_put(e, e->tower.slot[slot].id, SYS[sys].fk_annot, key, target, b.p, b.len);
    buf_free(&b);
    return rc;
}

/* ---- samples ------------------------------------------------------------------------------ */

typedef struct {
    double lat, lon, hdg;
    int has_trk;
    double trk;
    int gs;
    double alt_ft;
    int32_t alt_cm;
    int on_ground;
    int has_code, code_dec;
    uint16_t code;
} sample;

static int take_sample(nas *e, v2c_aircraft *a, sample *s)
{
    const v2_discrete *d = &a->m.disc;
    v2_pose p;
    double vn, ve, gs;
    memset(s, 0, sizeof *s);
    if (acx(a) == NULL || e->c == NULL || !a->have_state || v2c_pose(e->c, a, nas_now(e), &p) != 0)
        return -1;
    s->lat = lat_deg(p.lat);
    s->lon = lon_deg(p.lon);
    s->hdg = (double)p.hdg * (360.0 / 65536.0);
    s->alt_cm = p.alt;
    s->alt_ft = (double)p.alt / CM_PER_FT;
    s->on_ground = (a->m.flags & V2_MF_ON_GROUND) != 0;
    vn = (double)p.vn;
    ve = (double)p.ve;
    gs = sqrt(vn * vn + ve * ve) / CMS_PER_KT;
    s->gs = (int)floor(gs + 0.5);
    if (gs >= 1.0) {
        double h = atan2(ve, vn) * (180.0 / 3.14159265358979323846);
        s->has_trk = 1;
        s->trk = h < 0 ? h + 360.0 : h;
    }
    if (d->xpdr_mode != V2_XPDR_STANDBY) {
        s->has_code = 1;
        s->code = d->xpdr_code;
        s->code_dec = nas_code_decimal(d->xpdr_code);
    }
    return 0;
}

/* Height above the field of slot (the field's elevation once learned). */
static double height_ft(nas *e, int slot, const sample *s)
{
    const nas_tower_slot *t = &e->tower.slot[slot];
    if (s->on_ground)
        return 0.0;
    return t->have_field ? (double)(s->alt_cm - t->field_cm) / CM_PER_FT : s->alt_ft;
}

static void learn_field(nas *e, const sample *s)
{
    int i;
    if (!s->on_ground)
        return;
    for (i = 0; i < NAS_TWR_SLOTS; i++) {
        const nas_fac *f;
        nas_geo g;
        if (e->tower.slot[i].id[0] == '\0' || (f = slot_fac(e, i, NULL)) == NULL)
            continue;
        if (f->has_tower)
            g = f->tower;
        else if (f->has_said)
            g = f->said_tower;
        else
            continue;
        if (nas_dist_nm(g.lat, g.lon, s->lat, s->lon) <= 3.0) {
            e->tower.slot[i].have_field = 1;
            e->tower.slot[i].field_cm = s->alt_cm;
        }
    }
}

/* Does the topic of kind k at slot show a (its sample s)? */
static int wants(nas *e, const v2c_aircraft *a, int k, int slot, const sample *s)
{
    const nas_fac *f;
    nas_geo g;
    int sys = sys_of(k);
    double range, ceiling;
    if (k == K_GND)
        return s->on_ground;
    f = slot_fac(e, slot, NULL);
    if (f == NULL)
        return 0;
    if (k == K_CAB)
        return f->has_tower && f->has_cab &&
               nas_dist_nm(f->tower.lat, f->tower.lon, s->lat, s->lon) <= NAS_CAB_RANGE_NM &&
               height_ft(e, slot, s) <= (double)f->cab_ceiling_ft;
    if (sys_tower(f, sys, &g) != 0)
        return 0;
    range = sys == SYS_SAID ? NAS_SAID_RANGE_NM : (double)f->asdex_range_nm;
    ceiling = sys == SYS_SAID ? NAS_SAID_CEILING_FT : (double)f->asdex_ceiling_ft;
    if (nas_dist_nm(g.lat, g.lon, s->lat, s->lon) > range || height_ft(e, slot, s) > ceiling)
        return 0;
    if (is_track(k)) {
        nas_tower_annot an;
        annot_of(e, sys, slot, a->session, &an);
        return !an.terminated;
    }
    return 1;
}

/* ---- what the plan says ------------------------------------------------------------------- */

typedef struct {
    char type[8], wake[4], dest[9];
    char route[512];
} pinfo;

static void plan_info(const v2c_aircraft *a, pinfo *p)
{
    const nas_ac *x = acx(a);
    nas_equip q;
    char eq[65];
    v2_msg m;
    memset(p, 0, sizeof *p);
    if (x->fp != NULL && v2_msg_decode(slice_make((const char *)x->fp, x->fp_len), &m) == V2_MSG_OK) {
        slice_str(eq, sizeof eq, m.u.fp.plan.aircraft);
        slice_str(p->dest, sizeof p->dest, m.u.fp.plan.dest);
        slice_str(p->route, sizeof p->route, m.u.fp.plan.route);
    } else {
        copy_str(eq, sizeof eq, a->aircraft);
    }
    nas_equip_parse(eq, &q);
    copy_str(p->type, 5, q.type);
    copy_str(p->wake, sizeof p->wake, q.wake);
}

/* ---- records ------------------------------------------------------------------------------ */

typedef struct {
    nas *e;
    uint16_t code;
    uint64_t self;
    int dup;
} dup_ctx;

static void dup_one(void *ctx, v2c_aircraft *a)
{
    dup_ctx *d = ctx;
    if (!d->dup && is_pilot(a) && a->session != d->self && a->have_state && a->m.disc.xpdr_mode != V2_XPDR_STANDBY &&
        a->m.disc.xpdr_code == d->code)
        d->dup = 1;
}

/* Another aircraft in view squawks the same code (1200 is shared by design). */
static int dup_code(nas *e, const v2c_aircraft *a, const sample *s)
{
    dup_ctx d;
    if (!s->has_code || s->code == 01200u)
        return 0;
    d.e = e;
    d.code = s->code;
    d.self = a->session;
    d.dup = 0;
    v2c_each(e->c, dup_one, &d);
    return d.dup;
}

static int associated(const nas_ac *x, const sample *s)
{
    return x->fp != NULL || (x->have_track && x->trk.beacon <= 07777u && s->has_code && s->code == x->trk.beacon);
}

typedef struct {
    nas_asdex_track t;
    char cat[2], type[5], fix[4], sp1[8], sp2[8], coast_id[4];
} trk_buf;

static void fill_track(nas *e, v2c_aircraft *a, int sys, int slot, const sample *s, trk_buf *b)
{
    nas_ac *x = acx(a);
    nas_asdex_track *t = &b->t;
    nas_tower_annot an;
    pinfo p;
    int assoc = associated(x, s), fi = -1;
    const nas_fac *f = slot_fac(e, slot, &fi);
    memset(b, 0, sizeof *b);
    annot_of(e, sys, slot, a->session, &an);
    plan_info(a, &p);
    t->id = x->id;
    t->aircraft_id = x->name;
    t->voice = nas_voice_of(x);
    t->status = an.suspended ? NAS_AT_SUSPENDED : an.tagged ? NAS_AT_TAGGED : assoc ? NAS_AT_ASSOCIATED
                                                                                    : NAS_AT_UNASSOCIATED;
    t->has_loc = 1;
    t->lat = s->lat;
    t->lon = s->lon;
    t->hdg = s->hdg;
    t->has_alt = s->has_code;
    t->alt_ft = s->alt_ft;
    t->gs = s->gs;
    if (an.ov_beacon) {
        t->has_beacon = an.beacon >= 0;
        t->beacon = an.beacon;
    } else {
        t->has_beacon = s->has_code;
        t->beacon = s->code_dec;
    }
    t->dup_beacon = dup_code(e, a, s);
    t->callsign = (assoc || an.tagged) && !an.blanked ? x->name : "";
    copy_str(b->cat, sizeof b->cat, an.ov_cat ? an.cat : nas_asdex_category(p.wake));
    copy_str(b->type, sizeof b->type, an.ov_type ? an.type : p.type);
    if (an.ov_fix)
        copy_str(b->fix, sizeof b->fix, an.fix);
    else
        nas_asdex_fix(art(e), fi, sys == SYS_SAID, p.route, p.dest,
                      f == NULL ? 1 : sys == SYS_SAID ? f->said_dest_fix : f->asdex_dest_fix, b->fix);
    t->category = b->cat;
    t->type = b->type;
    t->fix = b->fix;
    if (x->have_track) {
        nas_trackrec tr;
        (void)nas_trk_get(e, a->label, &tr);
        copy_str(b->sp1, sizeof b->sp1, nas_sp1_visible(x->trk.scratchpad, &tr));
        copy_str(b->sp2, sizeof b->sp2, x->trk.scratchpad2);
    }
    t->sp1 = b->sp1;
    t->sp2 = b->sp2;
    copy_str(b->coast_id, sizeof b->coast_id, an.coast_id);
    t->coast_id = an.suspended ? b->coast_id : NULL;
}

static void put_target(nas *e, v2c_aircraft *a, int k, int slot, const sample *s, buf *b)
{
    nas_ac *x = acx(a);
    nas_asdex_target t;
    memset(&t, 0, sizeof t);
    t.aircraft_id = x->name;
    t.lat = s->lat;
    t.lon = s->lon;
    t.hist = x->tower.hist;
    t.nhist = x->tower.nhist;
    t.hdg = s->hdg;
    t.has_trk = s->has_trk;
    t.trk = s->trk;
    t.gs = s->gs;
    if (k == K_STGT) {
        nas_put_said_target(b, &t);
    } else {
        nas_tower_annot an;
        annot_of(e, SYS_ASDEX, slot, a->session, &an);
        t.inhibited = an.inhibited;
        nas_put_asdex_target(b, &t);
    }
}

static void put_kind(nas *e, v2c_aircraft *a, int k, int slot, const sample *s, buf *b, int enc)
{
    nas_ac *x = acx(a);
    pinfo p;
    switch (k) {
    case K_ATGT:
    case K_STGT: put_target(e, a, k, slot, s, b); return;
    case K_ATRK:
    case K_STRK: {
        trk_buf t;
        fill_track(e, a, sys_of(k), slot, s, &t);
        if (k == K_STRK)
            nas_put_said_track(b, &t.t, x->fp != NULL, enc);
        else
            nas_put_asdex_track(b, &t.t, enc);
        return;
    }
    case K_CAB: {
        nas_cab_aircraft c;
        double agl = height_ft(e, slot, s);
        plan_info(a, &p);
        memset(&c, 0, sizeof c);
        c.aircraft_id = x->name;
        c.voice = nas_voice_of(x);
        c.type = p.type;
        c.heavy = nas_wake_heavy(p.wake);
        c.lat = s->lat;
        c.lon = s->lon;
        c.hdg = s->hdg;
        c.has_trk = s->has_trk;
        c.trk = s->trk;
        c.alt_ft = s->alt_ft;
        c.agl_ft = agl > 0.0 ? agl : 0.0;
        nas_put_cab_aircraft(b, &c, enc);
        return;
    }
    default: {
        nas_ground_target g;
        plan_info(a, &p);
        memset(&g, 0, sizeof g);
        g.aircraft_id = x->name;
        g.voice = nas_voice_of(x);
        g.type = p.type;
        g.heavy = nas_wake_heavy(p.wake);
        g.lat = s->lat;
        g.lon = s->lon;
        g.hdg = s->hdg;
        g.has_trk = s->has_trk;
        g.trk = s->trk;
        g.has_reported = s->has_code;
        g.reported = s->code_dec;
        if (x->have_track && x->trk.beacon <= 07777u) {
            g.has_assigned = 1;
            g.assigned = nas_code_decimal(x->trk.beacon);
        }
        g.dest = p.dest[0] ? p.dest : NULL;
        nas_put_ground_target(b, &g, enc);
        return;
    }
    }
}

/* The id a kind's entity has: the track id for tracks, else the name. */
static const char *entity_id(const nas_ac *x, int k) { return is_track(k) ? x->id : x->tower.sent; }

static void call_ids(nas_conn *c, const char *target, const nas_topic *t, const char *id)
{
    buf *b = nas_call(c, target, 2);
    nas_topic_put(b, t);
    mp_array(b, 1);
    mp_str(b, id);
    nas_call_send(c);
}

/* ---- coasting tracks --------------------------------------------------------------------- */

/* Is a coast list id taken at slot (a coasting track, or a suspended one)? */
static int coast_id_used(nas *e, int sys, int slot, const char *id)
{
    size_t i;
    for (i = 0; i < NAS_ASDEX_COASTS; i++) {
        const nas_asdex_coast *k = &e->tower.coast[i];
        if (k->session != 0 && k->slot == slot && k->sys == sys && strcmp(k->coast_id, id) == 0)
            return 1;
    }
    for (i = 0; i < nas_frec_count(e); i++) {
        const nas_frec *r = nas_frec_at(e, i);
        nas_tower_annot an;
        if (r->kind != SYS[sys].fk_annot || strcmp(r->fac, e->tower.slot[slot].id) != 0 ||
            nas_read_tower_annot(slice_make((const char *)r->val, r->len), &an) != 0)
            continue;
        if (an.suspended && strcmp(an.coast_id, id) == 0)
            return 1;
    }
    return 0;
}

/* A free coast list id ("1".."99"). */
static void new_coast_id(nas *e, int sys, int slot, char out[4])
{
    unsigned i;
    for (i = 0; i < 99u; i++) {
        unsigned n = (e->tower.next_coast + i) % 99u + 1u;
        (void)nas_dec(out, 4, (long long)n, 0);
        if (!coast_id_used(e, sys, slot, out)) {
            e->tower.next_coast = n;
            return;
        }
    }
    (void)nas_dec(out, 4, (long long)(e->tower.next_coast % 99u + 1u), 0);
}

static nas_asdex_coast *coast_find(nas *e, int sys, uint64_t session, int slot)
{
    size_t i;
    for (i = 0; i < NAS_ASDEX_COASTS; i++) {
        nas_asdex_coast *k = &e->tower.coast[i];
        if (k->session == session && k->slot == slot && k->sys == sys && session != 0)
            return k;
    }
    return NULL;
}

static void put_coast(buf *b, const nas_asdex_coast *k, int enc)
{
    nas_asdex_track t;
    memset(&t, 0, sizeof t);
    t.id = k->id;
    t.aircraft_id = k->aircraft_id;
    t.voice = k->voice;
    t.status = NAS_AT_COASTING;
    t.has_loc = 1;
    t.lat = k->lat;
    t.lon = k->lon;
    t.hdg = k->hdg;
    t.has_alt = k->has_alt;
    t.alt_ft = k->alt_ft;
    t.has_beacon = k->has_beacon;
    t.beacon = k->beacon;
    t.callsign = k->callsign;
    t.category = k->cat;
    t.type = k->type;
    t.fix = k->fix;
    t.sp1 = k->sp1;
    t.sp2 = k->sp2;
    t.coast_id = k->coast_id;
    t.has_timeout = 1;
    t.timeout_s = k->until_s;
    if (k->sys == SYS_SAID)
        nas_put_said_track(b, &t, k->has_fp, enc);
    else
        nas_put_asdex_track(b, &t, enc);
}

/* To every track subscription of the coast's facility: its record, or
 * (del) its deletion. */
static void send_coast(nas *e, const nas_asdex_coast *k, int del)
{
    nas_conn *c = e->owner;
    int kt = SYS[k->sys].ktrk;
    size_t i;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE)
        return;
    for (i = 0; i < c->nsubs; i++) {
        buf *b;
        if (strcmp(c->subs[i].category, CAT[kt]) != 0 || slot_of(e, c->subs[i].facility, 0) != k->slot)
            continue;
        if (del) {
            call_ids(c, DEL[kt], &c->subs[i], k->id);
            continue;
        }
        b = nas_call(c, RECV[kt], 2);
        nas_topic_put(b, &c->subs[i]);
        mp_array(b, 1);
        put_coast(b, k, NAS_ENC_HUB);
        nas_call_send(c);
    }
}

/* a's track at slot lost its target: it coasts (s: the last sample). */
static void start_coast(nas *e, v2c_aircraft *a, int sys, int slot, const sample *s)
{
    nas_ac *x = acx(a);
    nas_asdex_coast *k = coast_find(e, sys, a->session, slot);
    trk_buf t;
    size_t i;
    if (k == NULL)
        for (i = 0; i < NAS_ASDEX_COASTS && k == NULL; i++)
            if (e->tower.coast[i].session == 0)
                k = &e->tower.coast[i];
    if (k == NULL) { /* full: the oldest goes */
        k = &e->tower.coast[0];
        for (i = 1; i < NAS_ASDEX_COASTS; i++)
            if (e->tower.coast[i].until < k->until)
                k = &e->tower.coast[i];
        send_coast(e, k, 1);
    }
    fill_track(e, a, sys, slot, s, &t);
    memset(k, 0, sizeof *k);
    k->session = a->session;
    k->slot = slot;
    k->sys = sys;
    k->until = nas_now(e) + NAS_COAST_US;
    k->until_s = nas_unix_s(e) + (int64_t)(NAS_COAST_US / 1000000u);
    copy_str(k->id, sizeof k->id, x->id);
    copy_str(k->aircraft_id, sizeof k->aircraft_id, x->name);
    copy_str(k->callsign, sizeof k->callsign, t.t.callsign);
    copy_str(k->cat, sizeof k->cat, t.cat);
    copy_str(k->type, sizeof k->type, t.type);
    copy_str(k->fix, sizeof k->fix, t.fix);
    copy_str(k->sp1, sizeof k->sp1, t.sp1);
    copy_str(k->sp2, sizeof k->sp2, t.sp2);
    if (t.t.coast_id != NULL)
        copy_str(k->coast_id, sizeof k->coast_id, t.t.coast_id);
    else
        new_coast_id(e, sys, slot, k->coast_id);
    k->voice = t.t.voice;
    k->has_beacon = t.t.has_beacon;
    k->beacon = t.t.beacon;
    k->has_alt = t.t.has_alt;
    k->alt_ft = t.t.alt_ft;
    k->has_fp = x->fp != NULL;
    k->lat = s->lat;
    k->lon = s->lon;
    k->hdg = s->hdg;
    send_coast(e, k, 0);
}

/* The track of a at slot is no longer shown: deleted, or coasting. */
static void track_gone(nas *e, v2c_aircraft *a, int k, int slot, const nas_topic *t, int have_s, const sample *s)
{
    nas_ac *x = acx(a);
    int sys = sys_of(k);
    const nas_fac *f = slot_fac(e, slot, NULL);
    double ceiling = sys == SYS_SAID ? NAS_SAID_CEILING_FT : f != NULL ? (double)f->asdex_ceiling_ft : 0.0;
    int departed = have_s && !s->on_ground && f != NULL && height_ft(e, slot, s) > ceiling;
    nas_tower_annot an;
    annot_of(e, sys, slot, a->session, &an);
    if (an.terminated || departed || !have_s) {
        call_ids(e->owner, DEL[k], t, x->id);
        return;
    }
    if (coast_find(e, sys, a->session, slot) == NULL)
        start_coast(e, a, sys, slot, s);
}

/* ---- pushing ---------------------------------------------------------------------------------- */

/* Delete the entities the client knows a by under an old name. */
static void forget_names(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    nas_conn *c = e->owner;
    size_t i;
    int k;
    for (k = 0; k < K_N; k++) {
        if (is_track(k) || x->tower.has[k] == 0)
            continue;
        for (i = 0; i < c->nsubs; i++) {
            int sl;
            if (strcmp(c->subs[i].category, CAT[k]) != 0 || (sl = slot_of(e, c->subs[i].facility, 0)) < 0 ||
                !(x->tower.has[k] & (1u << sl)))
                continue;
            call_ids(c, DEL[k], &c->subs[i], x->tower.sent);
        }
        x->tower.has[k] = 0;
    }
}

/* One entity of kind k for a, to every subscription of its kind: sent if
 * wanted, deleted (or coasting, for tracks) if the client has it and it is
 * no longer wanted. */
static void push_one(nas *e, v2c_aircraft *a, int k)
{
    nas_conn *c = e->owner;
    nas_ac *x = acx(a);
    sample s;
    size_t i;
    int have_s, any = 0;
    if (!ready(e) || !is_pilot(a) || !has_sub(c, CAT[k]))
        return;
    if (!is_track(k) && x->tower.sent[0] && strcmp(x->tower.sent, x->name) != 0)
        forget_names(e, a);
    have_s = take_sample(e, a, &s) == 0;
    for (i = 0; i < c->nsubs; i++) {
        int sl;
        uint8_t bit;
        buf *b;
        if (strcmp(c->subs[i].category, CAT[k]) != 0 || (sl = slot_of(e, c->subs[i].facility, 1)) < 0)
            continue;
        bit = (uint8_t)(1u << sl);
        if (!have_s || !wants(e, a, k, sl, &s)) {
            if (x->tower.has[k] & bit) {
                if (is_track(k))
                    track_gone(e, a, k, sl, &c->subs[i], have_s, &s);
                else
                    call_ids(c, DEL[k], &c->subs[i], entity_id(x, k));
                x->tower.has[k] &= (uint8_t)~bit;
            }
            continue;
        }
        if (is_track(k)) {
            nas_asdex_coast *ck = coast_find(e, sys_of(k), a->session, sl);
            if (ck != NULL)
                ck->session = 0; /* back: the record below replaces the coasting one */
        }
        b = nas_call(c, RECV[k], 2);
        nas_topic_put(b, &c->subs[i]);
        mp_array(b, 1);
        put_kind(e, a, k, sl, &s, b, NAS_ENC_HUB);
        nas_call_send(c);
        x->tower.has[k] |= bit;
        any = 1;
    }
    if (any && !is_track(k))
        copy_str(x->tower.sent, sizeof x->tower.sent, x->name);
}

static void push_all_kinds(nas *e, v2c_aircraft *a)
{
    int k;
    for (k = 0; k < K_N; k++)
        push_one(e, a, k);
}

/* Is any subscription of kind k wrong about a? */
static int membership_changed(nas *e, v2c_aircraft *a, int k, int have_s, const sample *s)
{
    nas_conn *c = e->owner;
    nas_ac *x = acx(a);
    size_t i;
    for (i = 0; i < c->nsubs; i++) {
        int sl, w;
        if (strcmp(c->subs[i].category, CAT[k]) != 0 || (sl = slot_of(e, c->subs[i].facility, 1)) < 0)
            continue;
        w = have_s && wants(e, a, k, sl, s);
        if (w != (int)((x->tower.has[k] >> sl) & 1u))
            return 1;
    }
    return 0;
}

/* ---- whole topics ------------------------------------------------------------------------------ */

typedef struct {
    nas *e;
    int k, slot;
    buf *b;
    uint32_t n;
    int count_only;
} walk_ctx;

static void walk_one(void *ctx, v2c_aircraft *a)
{
    walk_ctx *w = ctx;
    nas_ac *x = acx(a);
    sample s;
    uint8_t bit = (uint8_t)(1u << w->slot);
    if (!is_pilot(a))
        return;
    if (take_sample(w->e, a, &s) != 0 || !wants(w->e, a, w->k, w->slot, &s)) {
        if (!w->count_only)
            x->tower.has[w->k] &= (uint8_t)~bit;
        return;
    }
    if (!is_track(w->k) && x->tower.sent[0] && strcmp(x->tower.sent, x->name) != 0)
        return; /* renamed: push_one settles it */
    if (w->count_only) {
        w->n++;
        return;
    }
    if (w->n == 0)
        return;
    put_kind(w->e, a, w->k, w->slot, &s, w->b, NAS_ENC_HUB);
    x->tower.has[w->k] |= bit;
    if (!is_track(w->k))
        copy_str(x->tower.sent, sizeof x->tower.sent, x->name);
    w->n--;
}

static uint32_t coasts_at(nas *e, int sys, int slot)
{
    uint32_t n = 0;
    size_t i;
    for (i = 0; i < NAS_ASDEX_COASTS; i++)
        n += e->tower.coast[i].session != 0 && e->tower.coast[i].slot == slot && e->tower.coast[i].sys == sys;
    return n;
}

/* Every wanted entity of kind k in one call to one subscription (and the
 * coasting tracks, for tracks). */
static void send_all(nas *e, nas_conn *c, const nas_topic *t, int k)
{
    walk_ctx w;
    buf *b;
    uint32_t nc = 0;
    size_t i;
    memset(&w, 0, sizeof w);
    w.e = e;
    w.k = k;
    w.slot = slot_of(e, t->facility, 1);
    if (w.slot < 0)
        return;
    w.count_only = 1;
    v2c_each(e->c, walk_one, &w);
    if (is_track(k))
        nc = coasts_at(e, sys_of(k), w.slot);
    b = nas_call(c, RECV[k], 2);
    nas_topic_put(b, t);
    mp_array(b, w.n + nc);
    w.b = b;
    w.count_only = 0;
    v2c_each(e->c, walk_one, &w);
    while (w.n > 0) { /* never: keep the count right */
        mp_nil(b);
        w.n--;
    }
    for (i = 0; i < NAS_ASDEX_COASTS && nc > 0; i++) {
        const nas_asdex_coast *ck = &e->tower.coast[i];
        if (ck->session != 0 && ck->slot == w.slot && ck->sys == sys_of(k)) {
            put_coast(b, ck, NAS_ENC_HUB);
            nc--;
        }
    }
    nas_call_send(c);
}

/* Temporary data records: [has set, set, the rest of the record]. */
static int temp_decode(const nas_frec *r, int *has_preset, int *preset, const uint8_t **rest, size_t *n)
{
    if (r->len < 2)
        return -1;
    *has_preset = r->val[0] != 0;
    *preset = r->val[1];
    *rest = r->val + 2;
    *n = r->len - 2u;
    return 0;
}

static void put_temp_rec(buf *b, const nas_frec *r)
{
    int hp = 0, pr = 0;
    const uint8_t *rest = NULL;
    size_t n = 0;
    (void)temp_decode(r, &hp, &pr, &rest, &n);
    nas_put_asdex_temp(b, r->key, hp, pr, rest, n);
}

/* Set records: [data id, name, active]. */
static int set_decode(const nas_frec *r, nas_asdex_preset *p)
{
    mp_reader rd;
    uint32_t n;
    int64_t id;
    memset(p, 0, sizeof *p);
    if (slice_to_i64(slice_cstr(r->key), &id) != 0 || id < 1 || id > NAS_ASDEX_PRESETS)
        return -1;
    p->id = (int)id;
    mp_reader_init(&rd, r->val, r->len);
    if (mp_read_array(&rd, &n) != 0 || n < 3 || mp_read_cstr(&rd, p->data_id, sizeof p->data_id) != 0 ||
        mp_read_cstr(&rd, p->name, sizeof p->name) != 0 || mp_read_bool(&rd, &p->active) != 0)
        return -1;
    return 0;
}

static void put_set_rec(buf *b, const nas_frec *r)
{
    nas_asdex_preset p;
    (void)set_decode(r, &p);
    nas_put_asdex_preset(b, p.id, p.data_id, p.name, p.active);
}

/* The records of one kind at a facility (only: just that one). */
static void send_recs(nas *e, nas_conn *c, const nas_topic *t, uint8_t kind, const char *method, const nas_frec *only)
{
    uint32_t n = 0;
    size_t i;
    buf *b;
    (void)e;
    if (only == NULL)
        for (i = 0; i < nas_frec_count(e); i++) {
            const nas_frec *r = nas_frec_at(e, i);
            n += r->kind == kind && strcmp(r->fac, t->facility) == 0;
        }
    else
        n = 1;
    b = nas_call(c, method, 2);
    nas_topic_put(b, t);
    mp_array(b, n);
    for (i = 0; n > 0 && i < (only ? 1u : nas_frec_count(e)); i++) {
        const nas_frec *r = only ? only : nas_frec_at(e, i);
        if (r->kind != kind || strcmp(r->fac, t->facility) != 0)
            continue;
        if (kind == NAS_FK_ASDEX_TEMP || kind == NAS_FK_SAID_TEMP)
            put_temp_rec(b, r);
        else
            put_set_rec(b, r);
        n--;
    }
    while (n > 0) { /* never: keep the count right */
        mp_nil(b);
        n--;
    }
    nas_call_send(c);
}

static void send_safety(nas *e, nas_conn *c, const nas_topic *t)
{
    const nas_frec *r = nas_frec_get(e, t->facility, NAS_FK_ASDEX_SAFETY, "");
    buf *b = nas_call(c, "ReceiveAsdexSafetyLogicConfiguration", 2);
    nas_topic_put(b, t);
    if (r != NULL && r->len > 0)
        buf_put(b, r->val, r->len);
    else
        nas_put_asdex_safety_default(b);
    nas_call_send(c);
}

void nas_tower_push(nas *e, nas_conn *c, const nas_topic *t)
{
    int k, sys;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE || c != e->owner || e->c == NULL)
        return;
    nas_frec_sync(e, 0);
    for (k = 0; k < K_N; k++)
        if (strcmp(t->category, CAT[k]) == 0) {
            send_all(e, c, t, k);
            return;
        }
    if (slot_of(e, t->facility, 1) < 0)
        return;
    for (sys = 0; sys < SYS_N; sys++) {
        if (strcmp(t->category, SYS[sys].cat_temp) == 0)
            send_recs(e, c, t, SYS[sys].fk_temp, SYS[sys].recv_temp, NULL);
        else if (strcmp(t->category, SYS[sys].cat_sets) == 0)
            send_recs(e, c, t, SYS[sys].fk_set, SYS[sys].recv_sets, NULL);
    }
    if (strcmp(t->category, CAT_SAFETY) == 0) {
        send_safety(e, c, t);
    } else if (strcmp(t->category, CAT_HOLD) == 0) {
        buf *b = nas_call(c, "ReceiveAsdexHoldBars", 2); /* no hold bars without runway geometry */
        nas_topic_put(b, t);
        mp_array(b, 0);
        nas_call_send(c);
    }
}

/* ---- the sweep -------------------------------------------------------------------------------- */

typedef struct {
    nas *e;
    nas_conn *c;
    buf dgram;
} sweep_ctx;

static void udp_refresh(sweep_ctx *w, v2c_aircraft *a, int k, const sample *s)
{
    nas_conn *c = w->c;
    nas_ac *x = acx(a);
    size_t i;
    for (i = 0; i < c->nsubs; i++) {
        const nas_topic *t = &c->subs[i];
        udp_msg m;
        int sl;
        if (strcmp(t->category, CAT[k]) != 0 || (sl = slot_of(w->e, t->facility, 0)) < 0 ||
            !((x->tower.has[k] >> sl) & 1u))
            continue;
        buf_reset(&w->dgram);
        nas_put_udp_entity_head(&w->dgram, TOPIC_NUM[k], t->facility, t->has_subset, t->subset,
                                t->has_sector ? t->sector : NULL, ENTITY_NUM[k]);
        put_kind(w->e, a, k, sl, s, &w->dgram, NAS_ENC_UDP);
        if (w->dgram.err)
            continue;
        memset(&m, 0, sizeof m);
        m.buf = (uint8_t *)w->dgram.p;
        m.cap = m.len = w->dgram.len;
        m.addr = c->udp;
        (void)udp_send_batch(&w->e->udp, &m, 1);
    }
}

static void sweep_one(void *ctx, v2c_aircraft *a)
{
    sweep_ctx *w = ctx;
    nas *e = w->e;
    nas_ac *x = acx(a);
    sample s;
    int k, have_s;
    if (!is_pilot(a))
        return;
    have_s = take_sample(e, a, &s) == 0;
    if (have_s) {
        learn_field(e, &s);
        if (x->tower.have_last) {
            if (x->tower.nhist == NAS_ASDEX_HIST)
                x->tower.nhist--;
            memmove(&x->tower.hist[1], &x->tower.hist[0], sizeof x->tower.hist[0] * x->tower.nhist);
            x->tower.hist[0] = x->tower.last;
            x->tower.nhist++;
        }
        x->tower.have_last = 1;
        x->tower.last.lat = s.lat;
        x->tower.last.lon = s.lon;
    }
    for (k = 0; k < K_N; k++) {
        if (!has_sub(w->c, CAT[k]))
            continue;
        if (membership_changed(e, a, k, have_s, &s))
            push_one(e, a, k);
        else if (have_s && w->c->udp_ok)
            udp_refresh(w, a, k, &s);
    }
}

static void sweep(nas *e)
{
    nas_conn *c = e->owner;
    sweep_ctx w;
    size_t i;
    int k;
    if (!ready(e))
        return;
    nas_frec_sync(e, 0);
    for (i = 0; i < NAS_ASDEX_COASTS; i++) {
        nas_asdex_coast *ck = &e->tower.coast[i];
        if (ck->session != 0 && e->now >= ck->until) {
            send_coast(e, ck, 1);
            ck->session = 0;
        }
    }
    memset(&w, 0, sizeof w);
    w.e = e;
    w.c = c;
    buf_init(&w.dgram, 1400);
    v2c_each(e->c, sweep_one, &w);
    if (!c->udp_ok)
        for (i = 0; i < c->nsubs; i++)
            for (k = 0; k < K_N; k++)
                if (strcmp(c->subs[i].category, CAT[k]) == 0)
                    send_all(e, c, &c->subs[i], k);
    buf_free(&w.dgram);
}

static uint64_t v_poll(nas *e, uint64_t now)
{
    if (e->c == NULL)
        return UINT64_MAX;
    if (e->tower.next_sweep == 0 || now >= e->tower.next_sweep) {
        e->now = now;
        if (e->tower.next_sweep != 0)
            sweep(e);
        e->tower.next_sweep = now + NAS_TOWER_SWEEP_US;
    }
    return e->tower.next_sweep;
}

/* ---- the view ------------------------------------------------------------------------------------ */

static void v_bind(nas *e, v2c_aircraft *a)
{
    if (is_pilot(a) && a->have_state)
        push_all_kinds(e, a);
}

static void v_unbind(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    nas_conn *c = e->owner;
    sample s;
    size_t i;
    int k, have_s;
    if (!is_pilot(a) || !ready(e))
        return;
    have_s = take_sample(e, a, &s) == 0;
    for (k = 0; k < K_N; k++) {
        if (x->tower.has[k] == 0)
            continue;
        for (i = 0; i < c->nsubs; i++) {
            int sl;
            nas_tower_annot an;
            if (strcmp(c->subs[i].category, CAT[k]) != 0 || (sl = slot_of(e, c->subs[i].facility, 0)) < 0 ||
                !((x->tower.has[k] >> sl) & 1u))
                continue;
            if (is_track(k))
                annot_of(e, sys_of(k), sl, a->session, &an);
            if (is_track(k) && have_s && !an.terminated) {
                if (coast_find(e, sys_of(k), a->session, sl) == NULL)
                    start_coast(e, a, sys_of(k), sl, &s);
            } else {
                call_ids(c, DEL[k], &c->subs[i], entity_id(x, k));
            }
        }
        x->tower.has[k] = 0;
    }
}

static void v_state(nas *e, v2c_aircraft *a)
{
    sample s;
    int k, have_s;
    if (!is_pilot(a) || !ready(e))
        return;
    have_s = take_sample(e, a, &s) == 0;
    for (k = 0; k < K_N; k++)
        if (has_sub(e->owner, CAT[k]) && membership_changed(e, a, k, have_s, &s))
            push_one(e, a, k);
}

static void v_track(nas *e, v2c_aircraft *a, const nas_track *before)
{
    nas_ac *x = acx(a);
    int k;
    (void)before;
    if (!is_pilot(a))
        return;
    for (k = 0; k < K_N; k++)
        if (k != K_ATGT && k != K_STGT && x->tower.has[k] != 0)
            push_one(e, a, k);
}

static void v_plan(nas *e, v2c_aircraft *a)
{
    nas_ac *x = acx(a);
    int k;
    if (!is_pilot(a) || !a->have_state)
        return;
    for (k = 0; k < K_N; k++)
        if (k != K_ATGT && k != K_STGT && x->tower.has[k] != 0)
            push_one(e, a, k);
}

static void v_session(nas *e) { nas_frec_sync(e, 0); }

const nas_view_hooks nas_tower_view = {v_bind, v_unbind, v_state, v_track, v_plan, NULL, v_session, v_poll};

void nas_tower_reset(nas *e)
{
    e->tower.next_sweep = 0;
    memset(e->tower.coast, 0, sizeof e->tower.coast);
    memset(e->tower.slot, 0, sizeof e->tower.slot);
}

void nas_tower_free(nas *e) { memset(&e->tower, 0, sizeof e->tower); }

/* ---- shared records ---------------------------------------------------------------------------- */

/* To every subscription of cat at facility fac. */
static void each_sub_of(nas *e, const char *cat, const char *fac, void (*fn)(nas *, nas_conn *, const nas_topic *,
                                                                              const nas_frec *, int),
                        const nas_frec *r, int del)
{
    nas_conn *c = e->owner;
    size_t i;
    if (!nas_can_call(c) || e->state != NAS_S_ONLINE)
        return;
    for (i = 0; i < c->nsubs; i++)
        if (strcmp(c->subs[i].category, cat) == 0 && strcmp(c->subs[i].facility, fac) == 0)
            fn(e, c, &c->subs[i], r, del);
}

static void sub_temp(nas *e, nas_conn *c, const nas_topic *t, const nas_frec *r, int del)
{
    int sys = r->kind == NAS_FK_SAID_TEMP ? SYS_SAID : SYS_ASDEX;
    if (del)
        call_ids(c, SYS[sys].del_temp, t, r->key);
    else
        send_recs(e, c, t, r->kind, SYS[sys].recv_temp, r);
}

static void sub_set(nas *e, nas_conn *c, const nas_topic *t, const nas_frec *r, int del)
{
    int sys = r->kind == NAS_FK_SAID_SET ? SYS_SAID : SYS_ASDEX;
    if (del)
        call_ids(c, SYS[sys].del_sets, t, r->key);
    else
        send_recs(e, c, t, r->kind, SYS[sys].recv_sets, r);
}

static void sub_safety(nas *e, nas_conn *c, const nas_topic *t, const nas_frec *r, int del)
{
    (void)r, (void)del;
    send_safety(e, c, t);
}

void nas_tower_frec(nas *e, const nas_frec *r, int del)
{
    int sys;
    for (sys = 0; sys < SYS_N; sys++) {
        if (r->kind == SYS[sys].fk_annot) {
            int slot = slot_of(e, r->fac, 0);
            uint64_t target = hex_id(r->key);
            v2c_aircraft *a = target != 0 && e->c != NULL ? v2c_find_session(e->c, target) : NULL;
            nas_asdex_coast *ck = slot >= 0 ? coast_find(e, sys, target, slot) : NULL;
            nas_tower_annot an;
            if (ck != NULL) {
                /* a coasting track: terminated, or its coast list id changed */
                if (!del && nas_read_tower_annot(slice_make((const char *)r->val, r->len), &an) == 0) {
                    if (an.terminated) {
                        send_coast(e, ck, 1);
                        ck->session = 0;
                    } else if (an.suspended && strcmp(an.coast_id, ck->coast_id) != 0) {
                        copy_str(ck->coast_id, sizeof ck->coast_id, an.coast_id);
                        send_coast(e, ck, 0);
                    }
                }
            }
            if (is_pilot(a)) {
                push_one(e, a, SYS[sys].ktrk);
                if (sys == SYS_ASDEX)
                    push_one(e, a, K_ATGT);
            }
            return;
        }
        if (r->kind == SYS[sys].fk_temp) {
            each_sub_of(e, SYS[sys].cat_temp, r->fac, sub_temp, r, del);
            return;
        }
        if (r->kind == SYS[sys].fk_set) {
            each_sub_of(e, SYS[sys].cat_sets, r->fac, sub_set, r, del);
            return;
        }
    }
    if (r->kind == NAS_FK_ASDEX_SAFETY)
        each_sub_of(e, CAT_SAFETY, r->fac, sub_safety, r, del);
}

/* ---- commands ------------------------------------------------------------------------------------- */

#define NOT_ALLOWED "NOT ALLOWED IN CURRENT STATE"

typedef struct {
    nas *e;
    nas_conn *c;
    slice inv;
    const char *method;
    mp_reader *r;
    char fac[NAS_ID_MAX + 1];
    int slot, sys;
} cmd;

static void done(cmd *k) { nas_hub_complete_void(k->c->h, k->inv); }
static void fail(cmd *k, const char *text) { nas_fail(k->c, k->inv, k->method, text); }

/* May this session change shared state? (The display checks it too.) */
static int writable(cmd *k)
{
    nas *e = k->e;
    if (e->owner != k->c || e->state != NAS_S_ONLINE || !e->active || strcmp(e->role, "Observer") == 0) {
        fail(k, NOT_ALLOWED);
        return 0;
    }
    return 1;
}

/* A facility of this ARTCC with the command's surface display. */
static int surface_slot(cmd *k, const char *fac)
{
    nas_geo g;
    int slot = slot_of(k->e, fac, 1);
    if (slot < 0 || sys_tower(slot_fac(k->e, slot, NULL), k->sys, &g) != 0) {
        fail(k, "Unknown facility.");
        return -1;
    }
    return slot;
}

static v2c_aircraft *pilot_named(nas *e, const char *cs)
{
    v2c_aircraft *a = cs && cs[0] ? nas_find_name(e, cs) : NULL;
    return is_pilot(a) ? a : NULL;
}

static v2c_aircraft *pilot_by_id(nas *e, const char *id)
{
    v2c_aircraft *a = id && id[0] ? nas_find_id(e, id) : NULL;
    return is_pilot(a) ? a : NULL;
}

static int store(cmd *k, uint64_t target, const nas_tower_annot *an)
{
    if (annot_put(k->e, k->sys, k->slot, target, an) != 0) {
        fail(k, "Too much shared data.");
        return -1;
    }
    return 0;
}

/* The track's current shown values, to tell what an edit changed. */
static void current(nas *e, v2c_aircraft *a, int sys, int slot, trk_buf *t)
{
    sample s;
    if (take_sample(e, a, &s) != 0)
        memset(&s, 0, sizeof s);
    fill_track(e, a, sys, slot, &s, t);
}

/* Typed code digits (checked octal, up to four) in decimal form. */
static int code_digits(const char *s)
{
    int v = 0;
    for (; *s; s++)
        v = v * 10 + (*s - '0');
    return v;
}

/* Does a typed code say what the track shows? The display may drop
 * leading zeros ("123" for 0123). */
static int beacon_text_eq(const char *typed, const nas_asdex_track *t)
{
    if (!t->has_beacon)
        return typed[0] == '\0';
    return typed[0] != '\0' && code_digits(typed) == t->beacon;
}

static void c_edit(cmd *k)
{
    nas_asdex_edit ed;
    nas_tower_annot an;
    v2c_aircraft *a;
    nas_ac *x;
    trk_buf cur;
    if (nas_read_asdex_edit(k->r, &ed) != 0) {
        fail(k, "Malformed request.");
        return;
    }
    if (!writable(k))
        return;
    if (nas_asdex_edit_valid(&ed) != 0) {
        fail(k, "INVALID ENTRY");
        return;
    }
    copy_str(k->fac, sizeof k->fac, ed.facility);
    if ((k->slot = surface_slot(k, k->fac)) < 0)
        return;
    if ((a = pilot_by_id(k->e, ed.track_id)) == NULL) {
        fail(k, "NO TRACK");
        return;
    }
    x = acx(a);
    current(k->e, a, k->sys, k->slot, &cur);
    if (ed.callsign[0] && strcmp(ed.callsign, x->name) != 0) {
        fail(k, "INVALID ENTRY");
        return;
    }
    annot_of(k->e, k->sys, k->slot, a->session, &an);
    if (ed.callsign[0] && cur.t.callsign[0] == '\0') {
        an.blanked = 0;
        if (cur.t.status == NAS_AT_UNASSOCIATED)
            an.tagged = 1;
    } else if (ed.callsign[0] == '\0' && cur.t.callsign[0]) {
        an.blanked = 1;
    }
    if (!beacon_text_eq(ed.beacon, &cur.t)) {
        an.ov_beacon = 1;
        an.beacon = ed.beacon[0] ? code_digits(ed.beacon) : -1;
    }
    if (strcmp(ed.category, cur.cat) != 0) {
        an.ov_cat = 1;
        copy_str(an.cat, sizeof an.cat, ed.category);
    }
    if (strcmp(ed.type, cur.type) != 0) {
        an.ov_type = 1;
        copy_str(an.type, sizeof an.type, ed.type);
    }
    if (strcmp(ed.fix, cur.fix) != 0) {
        an.ov_fix = 1;
        copy_str(an.fix, sizeof an.fix, ed.fix);
    }
    if (store(k, a->session, &an) != 0)
        return;
    /* the scratchpads are the target's shared ones */
    if (strcmp(ed.sp1, cur.sp1) != 0)
        (void)nas_sp1_write(k->e, a, ed.sp1);
    if (strcmp(ed.sp2, cur.sp2) != 0)
        (void)nas_send_atc_data(k->e, V2_ATC_SCRATCHPAD2, a->session, ed.sp2);
    done(k);
}

/* A string argument that names something (not empty). */
static int arg_id(cmd *k, char *out, size_t cap)
{
    if (mp_read_cstr(k->r, out, cap) != 0 || out[0] == '\0') {
        fail(k, "Malformed request.");
        return -1;
    }
    return 0;
}

static int arg_int(cmd *k, int *out)
{
    int64_t v;
    if (mp_read_int(k->r, -1000000, 1000000, &v) != 0) {
        fail(k, "Malformed request.");
        return -1;
    }
    *out = (int)v;
    return 0;
}

static void c_tag(cmd *k)
{
    char aid[LNK_NAME_MAX + 1];
    nas_tower_annot an;
    v2c_aircraft *a;
    if (arg_id(k, aid, sizeof aid) != 0 || !writable(k))
        return;
    if ((a = pilot_named(k->e, aid)) == NULL) {
        fail(k, "NO TARGET");
        return;
    }
    annot_of(k->e, k->sys, k->slot, a->session, &an);
    an.tagged = 1;
    an.terminated = 0;
    an.blanked = 0;
    if (store(k, a->session, &an) == 0)
        done(k);
}

static nas_asdex_coast *coast_by_track(nas *e, int sys, const char *id, int slot)
{
    size_t i;
    for (i = 0; i < NAS_ASDEX_COASTS; i++) {
        nas_asdex_coast *ck = &e->tower.coast[i];
        if (ck->session != 0 && ck->slot == slot && ck->sys == sys && strcmp(ck->id, id) == 0)
            return ck;
    }
    return NULL;
}

static void c_terminate(cmd *k)
{
    char id[NAS_ASDEX_ID_MAX + 1];
    nas_tower_annot an;
    nas_asdex_coast *ck;
    v2c_aircraft *a;
    uint64_t target;
    if (arg_id(k, id, sizeof id) != 0 || !writable(k))
        return;
    ck = coast_by_track(k->e, k->sys, id, k->slot);
    a = pilot_by_id(k->e, id);
    if (ck == NULL && a == NULL) {
        fail(k, "NO TRACK");
        return;
    }
    target = a != NULL ? a->session : ck->session;
    annot_of(k->e, k->sys, k->slot, target, &an);
    an.terminated = 1;
    an.tagged = an.suspended = an.blanked = 0;
    an.coast_id[0] = '\0';
    if (store(k, target, &an) != 0)
        return;
    if ((ck = coast_by_track(k->e, k->sys, id, k->slot)) != NULL) {
        send_coast(k->e, ck, 1);
        ck->session = 0;
    }
    done(k);
}

static void c_suspend(cmd *k, int on)
{
    char id[NAS_ASDEX_ID_MAX + 1];
    nas_tower_annot an;
    v2c_aircraft *a;
    if (arg_id(k, id, sizeof id) != 0 || !writable(k))
        return;
    if ((a = pilot_by_id(k->e, id)) == NULL) {
        fail(k, "NO TRACK");
        return;
    }
    annot_of(k->e, k->sys, k->slot, a->session, &an);
    if (an.terminated) {
        fail(k, "NO TRACK");
        return;
    }
    if (on && !an.suspended) {
        an.suspended = 1;
        new_coast_id(k->e, k->sys, k->slot, an.coast_id);
    } else if (!on) {
        an.suspended = 0;
        an.coast_id[0] = '\0';
    }
    if (store(k, a->session, &an) == 0)
        done(k);
}

static void c_inhibit(cmd *k)
{
    char aid[LNK_NAME_MAX + 1];
    nas_tower_annot an;
    v2c_aircraft *a;
    if (arg_id(k, aid, sizeof aid) != 0 || !writable(k))
        return;
    if ((a = pilot_named(k->e, aid)) == NULL) {
        fail(k, "NO TARGET");
        return;
    }
    annot_of(k->e, k->sys, k->slot, a->session, &an);
    an.inhibited = !an.inhibited;
    if (store(k, a->session, &an) == 0)
        done(k);
}

static void c_enable_all(cmd *k)
{
    size_t i;
    if (!writable(k))
        return;
    done(k);
    /* every inhibited track of the facility (records move as they change:
     * start over after each) */
    for (i = 0; i < nas_frec_count(k->e);) {
        const nas_frec *r = nas_frec_at(k->e, i);
        nas_tower_annot an;
        if (r->kind == NAS_FK_ASDEX_ANNOT && strcmp(r->fac, k->fac) == 0 &&
            nas_read_tower_annot(slice_make((const char *)r->val, r->len), &an) == 0 && an.inhibited) {
            uint64_t target = hex_id(r->key);
            an.inhibited = 0;
            if (target == 0 || annot_put(k->e, SYS_ASDEX, k->slot, target, &an) != 0)
                i++;
            else
                i = 0;
            continue;
        }
        i++;
    }
}

/* ---- temporary data and its sets ---- */

static const nas_frec *temp_find(cmd *k, const char *id)
{
    return nas_frec_get(k->e, k->fac, SYS[k->sys].fk_temp, id);
}

static const nas_frec *set_find(cmd *k, int id)
{
    char key[12];
    if (nas_dec(key, sizeof key, (long long)id, 0) != 0 || id < 1)
        return NULL;
    return nas_frec_get(k->e, k->fac, SYS[k->sys].fk_set, key);
}

static int temp_write(cmd *k, const char *id, int has_preset, int preset, const void *rest, size_t n)
{
    uint8_t *v = malloc(n + 2u);
    int rc;
    if (v == NULL)
        return -1;
    v[0] = (uint8_t)(has_preset ? 1 : 0);
    v[1] = (uint8_t)(has_preset && preset > 0 && preset <= NAS_ASDEX_PRESETS ? preset : 0);
    if (n)
        memcpy(v + 2, rest, n);
    rc = nas_frec_put(k->e, k->fac, SYS[k->sys].fk_temp, id, 0, v, n + 2u);
    free(v);
    return rc;
}

static void c_add_temp(cmd *k)
{
    nas_asdex_temp_in in;
    int has_preset;
    if (nas_read_asdex_temp(k->r, &in) != 0) {
        fail(k, "Malformed temporary data.");
        return;
    }
    if (!writable(k))
        return;
    has_preset = in.has_preset && set_find(k, in.preset) != NULL;
    if (strlen(in.id) > NAS_FREC_KEY_MAX ||
        temp_write(k, in.id, has_preset, has_preset ? in.preset : 0, in.rest.p, in.rest.n) != 0) {
        fail(k, "TEMP DATA FULL");
        return;
    }
    done(k);
}

static void c_delete_temp(cmd *k)
{
    char id[NAS_ASDEX_ID_MAX + 1];
    if (arg_id(k, id, sizeof id) != 0 || !writable(k))
        return;
    if (temp_find(k, id) != NULL)
        nas_frec_del(k->e, k->fac, SYS[k->sys].fk_temp, id);
    done(k);
}

static void result_int(cmd *k, int has, int v)
{
    buf *b = nas_hub_begin_result(k->c->h, k->inv);
    if (has)
        mp_int(b, v);
    else
        mp_nil(b);
    nas_hub_send(k->c->h);
}

static int set_write(cmd *k, const nas_asdex_preset *p)
{
    char key[12];
    buf b;
    int rc;
    (void)nas_dec(key, sizeof key, (long long)p->id, 0);
    buf_init(&b, 256);
    mp_array(&b, 3);
    mp_str(&b, p->data_id);
    mp_str(&b, p->name);
    mp_bool(&b, p->active);
    rc = b.err ? -1 : nas_frec_put(k->e, k->fac, SYS[k->sys].fk_set, key, 0, b.p, b.len);
    buf_free(&b);
    return rc;
}

/* Save a piece of data into a set: nil saved, the set it is already in,
 * or -1 (no such set number, the set is taken, no such data). */
static void c_save_set(cmd *k)
{
    nas_asdex_preset p;
    const nas_frec *d;
    int hp = 0, pr = 0;
    const uint8_t *rest = NULL;
    size_t n = 0;
    uint8_t *copy;
    if (nas_read_asdex_preset(k->r, &p) != 0) {
        fail(k, "Malformed set.");
        return;
    }
    if (!writable(k))
        return;
    d = temp_find(k, p.data_id);
    if (p.id < 1 || p.id > NAS_ASDEX_PRESETS || set_find(k, p.id) != NULL || d == NULL || p.name[0] == '\0' ||
        temp_decode(d, &hp, &pr, &rest, &n) != 0) {
        result_int(k, 1, -1);
        return;
    }
    if (hp) {
        result_int(k, 1, pr);
        return;
    }
    copy = malloc(n ? n : 1u); /* the record moves when written */
    if (copy == NULL) {
        result_int(k, 1, -1);
        return;
    }
    if (n)
        memcpy(copy, rest, n);
    p.active = 1;
    if (set_write(k, &p) != 0 || temp_write(k, p.data_id, 1, p.id, copy, n) != 0) {
        free(copy);
        result_int(k, 1, -1);
        return;
    }
    free(copy);
    result_int(k, 0, 0);
}

static void c_toggle_set(cmd *k)
{
    nas_asdex_preset p;
    const nas_frec *r;
    int id;
    if (arg_int(k, &id) != 0 || !writable(k))
        return;
    if ((r = set_find(k, id)) == NULL || set_decode(r, &p) != 0) {
        fail(k, "INVALID SET");
        return;
    }
    p.active = !p.active;
    if (set_write(k, &p) != 0) {
        fail(k, "Too much shared data.");
        return;
    }
    done(k);
}

/* A set goes with its data. */
static void c_delete_set(cmd *k)
{
    nas_asdex_preset p;
    const nas_frec *r, *d;
    char key[12];
    int id, hp = 0, pr = 0;
    const uint8_t *rest;
    size_t n;
    if (arg_int(k, &id) != 0 || !writable(k))
        return;
    if ((r = set_find(k, id)) == NULL || set_decode(r, &p) != 0) {
        fail(k, "INVALID SET");
        return;
    }
    (void)nas_dec(key, sizeof key, (long long)id, 0);
    nas_frec_del(k->e, k->fac, SYS[k->sys].fk_set, key);
    done(k);
    d = temp_find(k, p.data_id);
    if (d != NULL && temp_decode(d, &hp, &pr, &rest, &n) == 0 && hp && pr == id)
        nas_frec_del(k->e, k->fac, SYS[k->sys].fk_temp, p.data_id);
}

static void c_safety(cmd *k)
{
    slice raw;
    if (nas_read_asdex_safety(k->r, &raw) != 0) {
        fail(k, "Malformed safety logic configuration.");
        return;
    }
    if (!writable(k))
        return;
    if (raw.n > V2_FACDATA_VALUE_MAX || nas_frec_put(k->e, k->fac, NAS_FK_ASDEX_SAFETY, "", 0, raw.p, raw.n) != 0) {
        fail(k, "Too much shared data.");
        return;
    }
    done(k);
}

/* ---- the table ---- */

typedef struct {
    const char *name;
    void (*fn)(cmd *k);
    int sys;
    int facility_arg;          /* the facility id comes first */
} cmd_row;

static void c_suspend_on(cmd *k) { c_suspend(k, 1); }
static void c_suspend_off(cmd *k) { c_suspend(k, 0); }

static const cmd_row CMDS[] = {
    {"EditAsdexDbFields", c_edit, SYS_ASDEX, 0},
    {"TagAsdexTarget", c_tag, SYS_ASDEX, 1},
    {"TerminateAsdexTrack", c_terminate, SYS_ASDEX, 1},
    {"SuspendAsdexTrack", c_suspend_on, SYS_ASDEX, 1},
    {"UnsuspendAsdexTrack", c_suspend_off, SYS_ASDEX, 1},
    {"InhibitAsdexAlerts", c_inhibit, SYS_ASDEX, 1},
    {"EnableAllAsdexAlerts", c_enable_all, SYS_ASDEX, 1},
    {"AddAsdexTempData", c_add_temp, SYS_ASDEX, 1},
    {"DeleteAsdexTempData", c_delete_temp, SYS_ASDEX, 1},
    {"SaveAsdexTempDataPreset", c_save_set, SYS_ASDEX, 1},
    {"ToggleAsdexTempDataPreset", c_toggle_set, SYS_ASDEX, 1},
    {"DeleteAsdexTempDataPreset", c_delete_set, SYS_ASDEX, 1},
    {"UpdateAsdexSafetyLogicConfiguration", c_safety, SYS_ASDEX, 1},
    {"EditSaabSaidDbFields", c_edit, SYS_SAID, 0},
    {"TagSaabSaidTarget", c_tag, SYS_SAID, 1},
    {"TerminateSaabSaidTrack", c_terminate, SYS_SAID, 1},
    {"SuspendSaabSaidTrack", c_suspend_on, SYS_SAID, 1},
    {"UnsuspendSaabSaidTrack", c_suspend_off, SYS_SAID, 1},
    {"AddSaabSaidTempData", c_add_temp, SYS_SAID, 1},
    {"DeleteSaabSaidTempData", c_delete_temp, SYS_SAID, 1},
    {"SaveSaabSaidTempDataPreset", c_save_set, SYS_SAID, 1},
    {"ToggleSaabSaidTempDataPreset", c_toggle_set, SYS_SAID, 1},
    {"DeleteSaabSaidTempDataPreset", c_delete_set, SYS_SAID, 1},
};

void nas_tower_call(nas *e, nas_conn *c, slice inv, const char *method, mp_reader *r)
{
    cmd k;
    size_t i;
    memset(&k, 0, sizeof k);
    k.e = e;
    k.c = c;
    k.inv = inv;
    k.method = method;
    k.r = r;
    k.slot = -1;
    for (i = 0; i < sizeof CMDS / sizeof CMDS[0]; i++) {
        if (strcmp(CMDS[i].name, method) != 0)
            continue;
        k.sys = CMDS[i].sys;
        if (CMDS[i].facility_arg) {
            if (mp_read_cstr(r, k.fac, sizeof k.fac) != 0)
                k.fac[0] = '\0';
            if ((k.slot = surface_slot(&k, k.fac)) < 0)
                return;
        }
        CMDS[i].fn(&k);
        return;
    }
    fail(&k, "Unknown tower command.");
}
